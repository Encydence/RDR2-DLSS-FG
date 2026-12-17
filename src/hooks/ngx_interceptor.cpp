#include "hooks/ngx_interceptor.h"
#include "hooks/dx12_hook.h"
#include "core/config.h"
#include "core/logger.h"

#if defined(RDR2_HAS_MINHOOK) && RDR2_HAS_MINHOOK
#include <MinHook.h>
#endif

#include <wrl/client.h>

namespace rdr2mod {

NGXInterceptor& NGXInterceptor::Instance() {
    static NGXInterceptor instance;
    return instance;
}

void NGXInterceptor::Install() {
    TryAttachToLoadedNGX();
}

void NGXInterceptor::Shutdown() {
    std::lock_guard<std::mutex> lock(mutex_);
    capturePool_.Reset();
    frameQueue_.clear();
    lastValidFrame_ = {};
    consecutiveEmptyPresents_ = 0;
    dlssHandle_ = nullptr;
    hooked_.store(false);
    capturedCount_.store(0);
}

void NGXInterceptor::ResetCapturePool() {
    std::lock_guard<std::mutex> lock(mutex_);
    capturePool_.Reset();
    frameQueue_.clear();
    lastValidFrame_ = {};
    consecutiveEmptyPresents_ = 0;
}

void NGXInterceptor::TryAttachToLoadedNGX() {
    if (hooked_.load()) {
        return;
    }

    // RDR2 loads NVIDIA's driver-side _nvngx.dll (from DriverStore) or a local nvngx.dll shim.
    const wchar_t* candidates[] = {
        L"_nvngx.dll",
        L"nvngx.dll",
    };

    for (const wchar_t* name : candidates) {
        HMODULE mod = GetModuleHandleW(name);
        if (mod && HookNGXModule(mod, name)) {
            return;
        }
    }
}

bool NGXInterceptor::HookNGXModule(HMODULE ngxModule, const wchar_t* moduleName) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (hooked_.load() || !ngxModule) {
        return hooked_.load();
    }

    void* createFn = reinterpret_cast<void*>(GetProcAddress(ngxModule, "NVSDK_NGX_D3D12_CreateFeature"));
    void* evalFn   = reinterpret_cast<void*>(GetProcAddress(ngxModule, "NVSDK_NGX_D3D12_EvaluateFeature"));

    if (!evalFn) {
        return false;
    }

#if defined(RDR2_HAS_MINHOOK) && RDR2_HAS_MINHOOK
    if (createFn) {
        if (MH_CreateHook(createFn, &Hooked_CreateFeature, reinterpret_cast<void**>(&origCreateFeature_)) == MH_OK) {
            MH_EnableHook(createFn);
        } else {
            LOG_WARN("MinHook failed to hook NVSDK_NGX_D3D12_CreateFeature (continuing with EvaluateFeature only).");
        }
    }

    if (MH_CreateHook(evalFn, &Hooked_EvaluateFeature, reinterpret_cast<void**>(&origEvaluateFeature_)) != MH_OK) {
        LOG_ERROR("MinHook failed to create hook on NVSDK_NGX_D3D12_EvaluateFeature.");
        return false;
    }

    MH_EnableHook(evalFn);
    ngxModule_ = ngxModule;
    hooked_.store(true);
    LOG_INFO("Hooked RDR2 NGX D3D12 pipeline in '%ls' (CreateFeature=%p, EvaluateFeature=%p).",
             moduleName, createFn, evalFn);
    return true;
#else
    LOG_WARN("MinHook disabled at build time; NGX D3D12 interception unavailable.");
    return false;
#endif
}

NGXInterceptor::NVSDK_NGX_Result __cdecl NGXInterceptor::Hooked_CreateFeature(
    ID3D12GraphicsCommandList* cmdList,
    uint32_t featureId,
    NVSDK_NGX_Parameter* params,
    NVSDK_NGX_Handle** outHandle) {
    auto& self = Instance();
    const NVSDK_NGX_Result res = self.origCreateFeature_(cmdList, featureId, params, outHandle);
    if (NGXSucceeded(res) && outHandle && *outHandle) {
        self.OnCreateFeature(featureId, params, *outHandle);
    }
    return res;
}

NGXInterceptor::NVSDK_NGX_Result __cdecl NGXInterceptor::Hooked_EvaluateFeature(
    ID3D12GraphicsCommandList* cmdList,
    const NVSDK_NGX_Handle* handle,
    const NVSDK_NGX_Parameter* params,
    void* progressCallback) {
    auto& self = Instance();
    const NVSDK_NGX_Result res = self.origEvaluateFeature_(cmdList, handle, params, progressCallback);
    if (NGXSucceeded(res)) {
        self.OnEvaluateFeaturePost(cmdList, handle, params);
    }
    return res;
}

void NGXInterceptor::OnCreateFeature(uint32_t featureId, NVSDK_NGX_Parameter* params, NVSDK_NGX_Handle* handle) {
    if (featureId != kNGXFeatureSuperSampling || !params) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    dlssHandle_ = handle;

    int flags = 0;
    if (NGXSucceeded(params->Get("DLSS.Feature.Create.Flags", &flags))) {
        featureDepthInverted_ = (flags & kDLSSFlagDepthInverted) != 0;
        featureMvLowRes_      = (flags & kDLSSFlagMVLowRes) != 0;
        featureMvJittered_    = (flags & kDLSSFlagMVJittered) != 0;
    }

    LOG_INFO("Captured RDR2 DLSS Super Resolution feature handle=%p (depthInverted=%d, mvLowRes=%d, mvJittered=%d).",
             handle,
             featureDepthInverted_ ? 1 : 0,
             featureMvLowRes_ ? 1 : 0,
             featureMvJittered_ ? 1 : 0);
}

void NGXInterceptor::OnEvaluateFeaturePost(
    ID3D12GraphicsCommandList* cmdList,
    const NVSDK_NGX_Handle* handle,
    const NVSDK_NGX_Parameter* params) {
    if (!cmdList || !params) {
        return;
    }

    if (dlssHandle_ && handle != dlssHandle_) {
        return;
    }

    // Skip GPU texture capture copies while Alt-Tabbed out of the game
    if (!DX12Hook::Instance().IsGameFocusedCached()) {
        return;
    }

    ID3D12Resource* depthRes = nullptr;
    ID3D12Resource* mvecRes = nullptr;
    ID3D12Resource* outputRes = nullptr;

    params->Get("Depth", &depthRes);
    params->Get("MotionVectors", &mvecRes);
    params->Get("Output", &outputRes);

    if (!depthRes || !mvecRes) {
        return;
    }

    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (FAILED(cmdList->GetDevice(IID_PPV_ARGS(&device))) || !device) {
        return;
    }

    const ModConfig cfg = ConfigManager::Instance().GetSnapshot();

    // Advance 6-frame ring slot so this frame's GPU copies cannot overwrite previous in-flight frames
    capturePool_.AdvanceFrame();

    // Right after NGX DLSS EvaluateFeature, Depth & MotionVectors are in
    // NON_PIXEL_SHADER_RESOURCE, and Output (upscaled HUD-less color) is in UNORDERED_ACCESS.
    const auto depthCopy = capturePool_.CopyTextureOnCommandList(
        device.Get(), cmdList, depthRes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, ResourceCapturePool::kSlotDepth);

    const auto mvecCopy = capturePool_.CopyTextureOnCommandList(
        device.Get(), cmdList, mvecRes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, ResourceCapturePool::kSlotMotionVector);

    ResourceCapturePool::CapturedTexture hudlessCopy{};
    if (cfg.enableHudlessCapture && outputRes &&
        outputRes->GetDesc().Format != DXGI_FORMAT_R16G16B16A16_FLOAT) {
        hudlessCopy = capturePool_.CopyTextureOnCommandList(
            device.Get(), cmdList, outputRes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, ResourceCapturePool::kSlotHudlessColor);
    }

    FrameResources frame{};
    frame.depth = depthCopy.resource;
    frame.depthState = depthCopy.state;
    frame.depthFormat = depthCopy.format;
    frame.depthWidth = depthCopy.width;
    frame.depthHeight = depthCopy.height;

    frame.motionVectors = mvecCopy.resource;
    frame.mvecState = mvecCopy.state;
    frame.mvecFormat = mvecCopy.format;
    frame.mvecWidth = mvecCopy.width;
    frame.mvecHeight = mvecCopy.height;

    frame.hudlessColor = hudlessCopy.resource;
    frame.hudlessState = hudlessCopy.state;
    frame.hudlessFormat = hudlessCopy.format;
    frame.hudlessWidth = hudlessCopy.width;
    frame.hudlessHeight = hudlessCopy.height;

    // Query active DLSS render subrect dimensions & offsets (critical when DLSS Quality/Balanced/Performance
    // renders into a top-left subrect of a full-res texture, e.g., 2560x1440 inside 3840x2160).
    unsigned int subW = 0, subH = 0;
    if (!NGXSucceeded(params->Get("DLSS.Render.Subrect.Dimensions.Width", &subW)) || subW == 0) {
        params->Get("Width", &subW);
    }
    if (!NGXSucceeded(params->Get("DLSS.Render.Subrect.Dimensions.Height", &subH)) || subH == 0) {
        params->Get("Height", &subH);
    }
    frame.renderWidth  = (subW > 0 && subW <= frame.mvecWidth)  ? subW : frame.mvecWidth;
    frame.renderHeight = (subH > 0 && subH <= frame.mvecHeight) ? subH : frame.mvecHeight;

    unsigned int depthBaseX = 0, depthBaseY = 0;
    unsigned int mvBaseX = 0, mvBaseY = 0;
    params->Get("DLSS.Input.Depth.Subrect.Base.X", &depthBaseX);
    params->Get("DLSS.Input.Depth.Subrect.Base.Y", &depthBaseY);
    params->Get("DLSS.Input.MV.Subrect.Base.X", &mvBaseX);
    params->Get("DLSS.Input.MV.Subrect.Base.Y", &mvBaseY);
    frame.depthSubrectLeft = depthBaseX;
    frame.depthSubrectTop  = depthBaseY;
    frame.mvecSubrectLeft  = mvBaseX;
    frame.mvecSubrectTop   = mvBaseY;

    const bool gotMvScaleX = NGXSucceeded(params->Get("MV.Scale.X", &frame.mvScaleX));
    const bool gotMvScaleY = NGXSucceeded(params->Get("MV.Scale.Y", &frame.mvScaleY));
    if (!gotMvScaleX) frame.mvScaleX = 1.0f;
    if (!gotMvScaleY) frame.mvScaleY = 1.0f;
    if (!NGXSucceeded(params->Get("Jitter.Offset.X", &frame.jitterX))) frame.jitterX = 0.0f;
    if (!NGXSucceeded(params->Get("Jitter.Offset.Y", &frame.jitterY))) frame.jitterY = 0.0f;

    int resetFlag = 0;
    if (NGXSucceeded(params->Get("Reset", &resetFlag))) {
        frame.reset = (resetFlag != 0);
    }

    frame.depthInverted = featureDepthInverted_;
    frame.mvLowRes = featureMvLowRes_;
    frame.mvJittered = featureMvJittered_;
    frame.validThisFrame = (frame.depth != nullptr && frame.motionVectors != nullptr);

    static uint32_t s_lastLoggedW = 0;
    static uint32_t s_lastLoggedH = 0;
    if (frame.validThisFrame) {
        const uint64_t count = capturedCount_.fetch_add(1);
        if (count == 0 || frame.renderWidth != s_lastLoggedW || frame.renderHeight != s_lastLoggedH) {
            s_lastLoggedW = frame.renderWidth;
            s_lastLoggedH = frame.renderHeight;
            LOG_INFO(
                "RDR2 DLSS frame #%llu captured! RenderSubrect=%ux%u, Depth=%ux%u (fmt=%d, base=%u,%u), "
                "MVec=%ux%u (fmt=%d, base=%u,%u), HUDLess=%ux%u (fmt=%d), "
                "NGX_MVScale=(%.4f[ok=%d], %.4f[ok=%d]), Jitter=(%.4f, %.4f), depthInv=%d, mvLowRes=%d, mvJittered=%d.",
                static_cast<unsigned long long>(count),
                frame.renderWidth, frame.renderHeight,
                frame.depthWidth, frame.depthHeight, static_cast<int>(frame.depthFormat), frame.depthSubrectLeft, frame.depthSubrectTop,
                frame.mvecWidth, frame.mvecHeight, static_cast<int>(frame.mvecFormat), frame.mvecSubrectLeft, frame.mvecSubrectTop,
                frame.hudlessWidth, frame.hudlessHeight, static_cast<int>(frame.hudlessFormat),
                frame.mvScaleX, gotMvScaleX ? 1 : 0,
                frame.mvScaleY, gotMvScaleY ? 1 : 0,
                frame.jitterX, frame.jitterY,
                frame.depthInverted ? 1 : 0, frame.mvLowRes ? 1 : 0, frame.mvJittered ? 1 : 0);
        }
    }

    if (frame.validThisFrame) {
        std::lock_guard<std::mutex> lock(mutex_);
        // Keep FIFO bounded (max 3 queued frames) so Present() always pairs 1:1 with the
        // matching EvaluateFeature() frame across RDR2's separate record & present threads.
        if (frameQueue_.size() >= 3) {
            frameQueue_.pop_front();
        }
        frameQueue_.push_back(frame);
        lastValidFrame_ = frame;
    }
}

FrameResources NGXInterceptor::ConsumeLatestFrameResources() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!frameQueue_.empty()) {
        FrameResources next = frameQueue_.front();
        frameQueue_.pop_front();
        consecutiveEmptyPresents_ = 0;
        return next;
    }

    // Transient 1-2 frame thread-scheduling jitter between RDR2's record thread and Present thread:
    // keep DLSS-G alive using lastValidFrame_ for a brief grace period instead of violently
    // toggling DLSSGMode eOn -> eOff -> eOn (which resets optical flow and causes flickering).
    // After 12 consecutive frames with no DLSS EvaluateFeature (real menu/loading screen), turn off.
    ++consecutiveEmptyPresents_;
    if (lastValidFrame_.validThisFrame && consecutiveEmptyPresents_ <= 12) {
        FrameResources fallback = lastValidFrame_;
        fallback.reset = false;
        return fallback;
    }

    return FrameResources{};
}

} // namespace rdr2mod
