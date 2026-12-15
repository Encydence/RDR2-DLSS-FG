#include "hooks/ngx_interceptor.h"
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
    latestResources_ = {};
    dlssHandle_ = nullptr;
    hooked_.store(false);
}

void NGXInterceptor::ResetCapturePool() {
    std::lock_guard<std::mutex> lock(mutex_);
    capturePool_.Reset();
    latestResources_ = {};
}

void NGXInterceptor::TryAttachToLoadedNGX() {
    if (hooked_.load()) {
        return;
    }

    // RDR2 loads NVIDIA's driver-side _nvngx.dll (or local nvngx_dlss.dll shim).
    const wchar_t* candidates[] = {
        L"_nvngx.dll",
        L"nvngx.dll",
    };

    for (const wchar_t* name : candidates) {
        HMODULE mod = GetModuleHandleW(name);
        if (mod && HookNGXModule(mod)) {
            return;
        }
    }
}

bool NGXInterceptor::HookNGXModule(HMODULE ngxModule) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (hooked_.load() || !ngxModule) {
        return hooked_.load();
    }

    auto* createFn = reinterpret_cast<void*>(GetProcAddress(ngxModule, "NVSDK_NGX_D3D12_CreateFeature"));
    auto* evalFn   = reinterpret_cast<void*>(GetProcAddress(ngxModule, "NVSDK_NGX_D3D12_EvaluateFeature"));

    fnGetResource_ = reinterpret_cast<PFN_ParamGetD3D12Resource>(
        GetProcAddress(ngxModule, "NVSDK_NGX_Parameter_GetD3d12Resource"));
    fnGetF_ = reinterpret_cast<PFN_ParamGetF>(GetProcAddress(ngxModule, "NVSDK_NGX_Parameter_GetF"));
    fnGetI_ = reinterpret_cast<PFN_ParamGetI>(GetProcAddress(ngxModule, "NVSDK_NGX_Parameter_GetI"));
    fnGetUI_ = reinterpret_cast<PFN_ParamGetUI>(GetProcAddress(ngxModule, "NVSDK_NGX_Parameter_GetUI"));

    if (!createFn || !evalFn || !fnGetResource_) {
        return false;
    }

#if defined(RDR2_HAS_MINHOOK) && RDR2_HAS_MINHOOK
    if (MH_CreateHook(createFn, &Hooked_CreateFeature, reinterpret_cast<void**>(&origCreateFeature_)) != MH_OK) {
        LOG_ERROR("MinHook failed to create hook on NVSDK_NGX_D3D12_CreateFeature.");
        return false;
    }
    if (MH_CreateHook(evalFn, &Hooked_EvaluateFeature, reinterpret_cast<void**>(&origEvaluateFeature_)) != MH_OK) {
        LOG_ERROR("MinHook failed to create hook on NVSDK_NGX_D3D12_EvaluateFeature.");
        return false;
    }

    MH_EnableHook(createFn);
    MH_EnableHook(evalFn);
    ngxModule_ = ngxModule;
    hooked_.store(true);
    LOG_INFO("Hooked RDR2 NGX D3D12 pipeline (NVSDK_NGX_D3D12_CreateFeature + EvaluateFeature).");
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
    if (res == kNGXResultSuccess && outHandle && *outHandle) {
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
    if (res == kNGXResultSuccess) {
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
    if (fnGetI_ && fnGetI_(params, "DLSS.Feature.Create.Flags", &flags) == kNGXResultSuccess) {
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

    ID3D12Resource* depthRes = nullptr;
    ID3D12Resource* mvecRes = nullptr;
    ID3D12Resource* outputRes = nullptr;

    fnGetResource_(params, "Depth", &depthRes);
    fnGetResource_(params, "MotionVectors", &mvecRes);
    fnGetResource_(params, "Output", &outputRes);

    if (!depthRes || !mvecRes) {
        return;
    }

    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (FAILED(cmdList->GetDevice(IID_PPV_ARGS(&device))) || !device) {
        return;
    }

    const ModConfig cfg = ConfigManager::Instance().GetSnapshot();

    // Right after NGX DLSS EvaluateFeature, Depth & MotionVectors are in
    // NON_PIXEL_SHADER_RESOURCE, and Output (upscaled HUD-less color) is in UNORDERED_ACCESS.
    const auto depthCopy = capturePool_.CopyTextureOnCommandList(
        device.Get(), cmdList, depthRes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, ResourceCapturePool::kSlotDepth);

    const auto mvecCopy = capturePool_.CopyTextureOnCommandList(
        device.Get(), cmdList, mvecRes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, ResourceCapturePool::kSlotMotionVector);

    ResourceCapturePool::CapturedTexture hudlessCopy{};
    if (cfg.enableHudlessCapture && outputRes) {
        hudlessCopy = capturePool_.CopyTextureOnCommandList(
            device.Get(), cmdList, outputRes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, ResourceCapturePool::kSlotHudlessColor);
    }

    FrameResources frame{};
    frame.depth = depthCopy.resource;
    frame.depthState = depthCopy.state;
    frame.depthWidth = depthCopy.width;
    frame.depthHeight = depthCopy.height;

    frame.motionVectors = mvecCopy.resource;
    frame.mvecState = mvecCopy.state;
    frame.mvecWidth = mvecCopy.width;
    frame.mvecHeight = mvecCopy.height;

    frame.hudlessColor = hudlessCopy.resource;
    frame.hudlessState = hudlessCopy.state;
    frame.hudlessWidth = hudlessCopy.width;
    frame.hudlessHeight = hudlessCopy.height;

    if (fnGetF_) {
        fnGetF_(params, "Jitter.Offset.X", &frame.jitterX);
        fnGetF_(params, "Jitter.Offset.Y", &frame.jitterY);
        if (fnGetF_(params, "MV.Scale.X", &frame.mvScaleX) != kNGXResultSuccess) frame.mvScaleX = 1.0f;
        if (fnGetF_(params, "MV.Scale.Y", &frame.mvScaleY) != kNGXResultSuccess) frame.mvScaleY = 1.0f;
    }

    int resetFlag = 0;
    if (fnGetI_ && fnGetI_(params, "Reset", &resetFlag) == kNGXResultSuccess) {
        frame.reset = (resetFlag != 0);
    }

    frame.depthInverted = featureDepthInverted_;
    frame.mvLowRes = featureMvLowRes_;
    frame.mvJittered = featureMvJittered_;
    frame.validThisFrame = (frame.depth != nullptr && frame.motionVectors != nullptr);

    std::lock_guard<std::mutex> lock(mutex_);
    latestResources_ = frame;
}

FrameResources NGXInterceptor::ConsumeLatestFrameResources() {
    std::lock_guard<std::mutex> lock(mutex_);
    FrameResources copy = latestResources_;
    latestResources_.validThisFrame = false;
    return copy;
}

} // namespace rdr2mod
