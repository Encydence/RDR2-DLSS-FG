#pragma once

#include "hooks/resource_capture.h"
#include "streamline/streamline_bridge.h"

#include <Windows.h>
#include <d3d12.h>
#include <atomic>
#include <cstdint>
#include <mutex>

namespace rdr2mod {

// Hooks RDR2's native NVIDIA NGX D3D12 DLSS path (_nvngx.dll) to extract the
// exact Depth buffer, Motion Vectors, Jitter offsets, MV scale, Reset flag, and
// pre-HUD DLSS Output color buffer with zero fragile RAGE memory offsets.
class NGXInterceptor {
public:
    static NGXInterceptor& Instance();

    void Install();
    void Shutdown();

    // Try attaching hooks if _nvngx.dll was loaded after startup
    void TryAttachToLoadedNGX();

    // Retrieve the latest captured frame resources (and clear validThisFrame after consumption)
    FrameResources ConsumeLatestFrameResources();
    void ResetCapturePool();

    bool IsHooked() const { return hooked_.load(); }

private:
    NGXInterceptor() = default;

    // Minimal NGX C ABI types (matching nvsdk_ngx_defs.h / nvsdk_ngx_params.h)
    using NVSDK_NGX_Result = uint32_t;
    struct NVSDK_NGX_Parameter;
    struct NVSDK_NGX_Handle;

    static constexpr NVSDK_NGX_Result kNGXResultSuccess = 0x1;
    static constexpr uint32_t kNGXFeatureSuperSampling = 1;
    static constexpr int kDLSSFlagDepthInverted = 1 << 2;
    static constexpr int kDLSSFlagMVLowRes      = 1 << 3;
    static constexpr int kDLSSFlagMVJittered    = 1 << 4;

    using PFN_CreateFeature = NVSDK_NGX_Result(__cdecl*)(
        ID3D12GraphicsCommandList*,
        uint32_t,
        NVSDK_NGX_Parameter*,
        NVSDK_NGX_Handle**);

    using PFN_EvaluateFeature = NVSDK_NGX_Result(__cdecl*)(
        ID3D12GraphicsCommandList*,
        const NVSDK_NGX_Handle*,
        const NVSDK_NGX_Parameter*,
        void*);

    using PFN_ParamGetD3D12Resource = NVSDK_NGX_Result(__cdecl*)(const NVSDK_NGX_Parameter*, const char*, ID3D12Resource**);
    using PFN_ParamGetF = NVSDK_NGX_Result(__cdecl*)(const NVSDK_NGX_Parameter*, const char*, float*);
    using PFN_ParamGetI = NVSDK_NGX_Result(__cdecl*)(const NVSDK_NGX_Parameter*, const char*, int*);
    using PFN_ParamGetUI = NVSDK_NGX_Result(__cdecl*)(const NVSDK_NGX_Parameter*, const char*, uint32_t*);

    static NVSDK_NGX_Result __cdecl Hooked_CreateFeature(
        ID3D12GraphicsCommandList* cmdList,
        uint32_t featureId,
        NVSDK_NGX_Parameter* params,
        NVSDK_NGX_Handle** outHandle);

    static NVSDK_NGX_Result __cdecl Hooked_EvaluateFeature(
        ID3D12GraphicsCommandList* cmdList,
        const NVSDK_NGX_Handle* handle,
        const NVSDK_NGX_Parameter* params,
        void* progressCallback);

    void OnCreateFeature(uint32_t featureId, NVSDK_NGX_Parameter* params, NVSDK_NGX_Handle* handle);
    void OnEvaluateFeaturePost(
        ID3D12GraphicsCommandList* cmdList,
        const NVSDK_NGX_Handle* handle,
        const NVSDK_NGX_Parameter* params);

    bool HookNGXModule(HMODULE ngxModule);

    std::mutex mutex_;
    std::atomic<bool> hooked_{false};
    HMODULE ngxModule_ = nullptr;

    PFN_CreateFeature origCreateFeature_ = nullptr;
    PFN_EvaluateFeature origEvaluateFeature_ = nullptr;

    PFN_ParamGetD3D12Resource fnGetResource_ = nullptr;
    PFN_ParamGetF fnGetF_ = nullptr;
    PFN_ParamGetI fnGetI_ = nullptr;
    PFN_ParamGetUI fnGetUI_ = nullptr;

    const NVSDK_NGX_Handle* dlssHandle_ = nullptr;
    bool featureDepthInverted_ = true;
    bool featureMvLowRes_ = true;
    bool featureMvJittered_ = false;

    ResourceCapturePool capturePool_;
    FrameResources latestResources_{};
};

} // namespace rdr2mod
