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
    pendingByCmdList_.clear();
    submittedFrame_ = {};
    hasNewSubmittedFrame_ = false;
    latestRecordedFrame_ = {};
    hasLatestRecordedFallback_ = false;
    lastValidFrame_ = {};
    consecutiveEmptyPresents_ = 0;
    dlssHandle_ = nullptr;
    hooked_.store(false);
    capturedCount_.store(0);
}

void NGXInterceptor::ResetCapturePool() {
    std::lock_guard<std::mutex> lock(mutex_);
    capturePool_.Reset();
    pendingByCmdList_.clear();
    submittedFrame_ = {};
    hasNewSubmittedFrame_ = false;
    latestRecordedFrame_ = {};
    hasLatestRecordedFallback_ = false;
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

    // Capture Depth (Plane 0 only) and MotionVectors BEFORE NGX DLSS runs, when RDR2 has
    // guaranteed them to be in clean NON_PIXEL_SHADER_RESOURCE state.
    FrameResources captured{};
    size_t ringSlot = 0;
    const bool preCaptured = self.CaptureInputsBeforeEvaluate(cmdList, handle, params, captured, ringSlot);

    const NVSDK_NGX_Result res = self.origEvaluateFeature_(cmdList, handle, params, progressCallback);
    if (NGXSucceeded(res) && preCaptured) {
        self.CommitCapturedFrame(cmdList, params, captured, ringSlot);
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

bool NGXInterceptor::CaptureInputsBeforeEvaluate(
    ID3D12GraphicsCommandList* cmdList,
    const NVSDK_NGX_Handle* handle,
    const NVSDK_NGX_Parameter* params,
    FrameResources& outFrame,
    size_t& outRingSlot) {
    if (!cmdList || !params) {
        return false;
    }

    if (dlssHandle_ && handle != dlssHandle_) {
        return false;
    }

    ID3D12Resource* depthRes = nullptr;
    ID3D12Resource* mvecRes = nullptr;
    params->Get("Depth", &depthRes);
    params->Get("MotionVectors", &mvecRes);

    if (!depthRes || !mvecRes) {
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (FAILED(cmdList->GetDevice(IID_PPV_ARGS(&device))) || !device) {
        return false;
    }

    // Acquire a dedicated slot in the 16-frame ring buffer so concurrent worker threads
    // and in-flight 2x-6x MFG frames can never overwrite each other's Depth / MVec copies.
    outRingSlot = capturePool_.AcquireNextRingSlot();

    const auto depthCopy = capturePool_.CopyTextureOnCommandList(
        device.Get(), cmdList, depthRes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, outRingSlot, ResourceCapturePool::kSlotDepth);

    const auto mvecCopy = capturePool_.CopyTextureOnCommandList(
        device.Get(), cmdList, mvecRes, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, outRingSlot, ResourceCapturePool::kSlotMotionVector);

    outFrame = {};
    outFrame.depth = depthCopy.resource;
    outFrame.depthState = depthCopy.state;
    outFrame.depthFormat = depthCopy.format;
    outFrame.depthWidth = depthCopy.width;
    outFrame.depthHeight = depthCopy.height;

    outFrame.motionVectors = mvecCopy.resource;
    outFrame.mvecState = mvecCopy.state;
    outFrame.mvecFormat = mvecCopy.format;
    outFrame.mvecWidth = mvecCopy.width;
    outFrame.mvecHeight = mvecCopy.height;

    outFrame.validThisFrame = (outFrame.depth != nullptr && outFrame.motionVectors != nullptr);
    return outFrame.validThisFrame;
}

void NGXInterceptor::CommitCapturedFrame(
    ID3D12GraphicsCommandList* cmdList,
    const NVSDK_NGX_Parameter* params,
    FrameResources& frame,
    size_t ringSlot) {
    if (!cmdList || !params || !frame.validThisFrame) {
        return;
    }

    // Only copy DLSS Output if enabled AND not pre-tonemap FP16 (avoids wasting ~66 MB/frame
    // of 4K VRAM bandwidth and an unnecessary UAV barrier on RDR2's live DLSS output buffer).
    const ModConfig cfg = ConfigManager::Instance().GetSnapshot();
    ID3D12Resource* outputRes = nullptr;
    params->Get("Output", &outputRes);
    if (cfg.enableHudlessCapture && outputRes &&
        outputRes->GetDesc().Format != DXGI_FORMAT_R16G16B16A16_FLOAT) {
        Microsoft::WRL::ComPtr<ID3D12Device> device;
        if (SUCCEEDED(cmdList->GetDevice(IID_PPV_ARGS(&device))) && device) {
            const auto hudlessCopy = capturePool_.CopyTextureOnCommandList(
                device.Get(), cmdList, outputRes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, ringSlot, ResourceCapturePool::kSlotHudlessColor);
            frame.hudlessColor = hudlessCopy.resource;
            frame.hudlessState = hudlessCopy.state;
            frame.hudlessFormat = hudlessCopy.format;
            frame.hudlessWidth = hudlessCopy.width;
            frame.hudlessHeight = hudlessCopy.height;
        }
    }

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
        const uint64_t seq = ++captureSeq_;
        ID3D12CommandList* baseCmdList = static_cast<ID3D12CommandList*>(cmdList);

        bool replaced = false;
        for (auto& entry : pendingByCmdList_) {
            if (entry.cmdList == baseCmdList) {
                entry.frame = frame;
                entry.captureSeq = seq;
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            if (pendingByCmdList_.size() >= 16) {
                pendingByCmdList_.erase(pendingByCmdList_.begin());
                ++droppedPendingCount_;
            }
            pendingByCmdList_.push_back(PendingCmdFrame{baseCmdList, frame, seq});
        }

        latestRecordedFrame_ = frame;
        hasLatestRecordedFallback_ = true;
    }
}

void NGXInterceptor::OnCommandListsExecuted(UINT numCommandLists, ID3D12CommandList* const* ppCommandLists) {
    if (numCommandLists == 0 || !ppCommandLists) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (pendingByCmdList_.empty()) {
        return;
    }

    uint64_t highestMatchedSeq = 0;
    for (UINT i = 0; i < numCommandLists; ++i) {
        ID3D12CommandList* execList = ppCommandLists[i];
        if (!execList) {
            continue;
        }
        for (auto it = pendingByCmdList_.begin(); it != pendingByCmdList_.end(); ++it) {
            if (it->cmdList == execList) {
                if (it->captureSeq >= highestMatchedSeq) {
                    highestMatchedSeq = it->captureSeq;
                    submittedFrame_ = it->frame;
                    hasNewSubmittedFrame_ = true;
                }
                pendingByCmdList_.erase(it);
                ++matchedExecCount_;
                if (matchedExecCount_ == 1) {
                    LOG_INFO("NGX->ExecuteCommandLists 1:1 command-list pairing verified (exact frame sync active).");
                }
                break;
            }
        }
    }

    // Discard any stale unsubmitted command lists older than the frame just submitted to GPU
    if (highestMatchedSeq > 0 && !pendingByCmdList_.empty()) {
        for (auto it = pendingByCmdList_.begin(); it != pendingByCmdList_.end(); ) {
            if (it->captureSeq < highestMatchedSeq) {
                it = pendingByCmdList_.erase(it);
                ++droppedPendingCount_;
            } else {
                ++it;
            }
        }
    }
}

FrameResources NGXInterceptor::ConsumeLatestFrameResources() {
    std::lock_guard<std::mutex> lock(mutex_);

    if (hasNewSubmittedFrame_) {
        hasNewSubmittedFrame_ = false;
        consecutiveEmptyPresents_ = 0;
        lastValidFrame_ = submittedFrame_;
        ++directMatchedPresents_;

        if (!loggedSyncSummary_ && directMatchedPresents_ >= 120) {
            loggedSyncSummary_ = true;
            LOG_INFO(
                "Frame sync check (120 presents): cmdListMatches=%llu, directMatched=%llu, emptyPresents=%llu, droppedPending=%llu.",
                static_cast<unsigned long long>(matchedExecCount_),
                static_cast<unsigned long long>(directMatchedPresents_),
                static_cast<unsigned long long>(emptyPresentCount_),
                static_cast<unsigned long long>(droppedPendingCount_));
        }
        return submittedFrame_;
    }

    // Fallback only before the first ExecuteCommandLists match (in case a secondary queue wasn't hooked)
    if (matchedExecCount_ == 0 && hasLatestRecordedFallback_) {
        hasLatestRecordedFallback_ = false;
        consecutiveEmptyPresents_ = 0;
        lastValidFrame_ = latestRecordedFrame_;
        return latestRecordedFrame_;
    }

    // Transient 1-2 frame jitter or transition to pause/loading screen: keep DLSS-G alive briefly
    // instead of toggling eOn -> eOff -> eOn on a single missed frame, then turn off cleanly.
    ++consecutiveEmptyPresents_;
    ++emptyPresentCount_;
    if (lastValidFrame_.validThisFrame && consecutiveEmptyPresents_ <= 6) {
        FrameResources fallback = lastValidFrame_;
        fallback.reset = false;
        return fallback;
    }

    return FrameResources{};
}

} // namespace rdr2mod
