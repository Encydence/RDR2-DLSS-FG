#pragma once

#include "hooks/resource_capture.h"
#include "streamline/streamline_bridge.h"

#include <Windows.h>
#include <d3d12.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

struct ID3D11Resource;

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

    // Called from ID3D12CommandQueue::ExecuteCommandLists to promote the exact
    // command-list's captured Depth/MVec resources in strict GPU submission order.
    void OnCommandListsExecuted(UINT numCommandLists, ID3D12CommandList* const* ppCommandLists);

    // Retrieve the exact submitted frame resources for the upcoming Present()
    FrameResources ConsumeLatestFrameResources();
    void ResetCapturePool();

    bool IsHooked() const { return hooked_.load(); }
    bool HasCapturedFrames() const { return capturedCount_.load() > 0; }

private:
    NGXInterceptor() = default;

    using NVSDK_NGX_Result = uint32_t;
    struct NVSDK_NGX_Handle;

    // Exact C++ virtual interface from NVIDIA nvsdk_ngx_params.h (MSVC x64 vtable ABI)
    struct NVSDK_NGX_Parameter {
        virtual void Set(const char* InName, unsigned long long InValue) = 0;
        virtual void Set(const char* InName, float InValue) = 0;
        virtual void Set(const char* InName, double InValue) = 0;
        virtual void Set(const char* InName, unsigned int InValue) = 0;
        virtual void Set(const char* InName, int InValue) = 0;
        virtual void Set(const char* InName, ID3D11Resource* InValue) = 0;
        virtual void Set(const char* InName, ID3D12Resource* InValue) = 0;
        virtual void Set(const char* InName, void* InValue) = 0;

        virtual NVSDK_NGX_Result Get(const char* InName, unsigned long long* OutValue) const = 0;
        virtual NVSDK_NGX_Result Get(const char* InName, float* OutValue) const = 0;
        virtual NVSDK_NGX_Result Get(const char* InName, double* OutValue) const = 0;
        virtual NVSDK_NGX_Result Get(const char* InName, unsigned int* OutValue) const = 0;
        virtual NVSDK_NGX_Result Get(const char* InName, int* OutValue) const = 0;
        virtual NVSDK_NGX_Result Get(const char* InName, ID3D11Resource** OutValue) const = 0;
        virtual NVSDK_NGX_Result Get(const char* InName, ID3D12Resource** OutValue) const = 0;
        virtual NVSDK_NGX_Result Get(const char* InName, void** OutValue) const = 0;

        virtual void Reset() = 0;
    };

    static bool NGXSucceeded(NVSDK_NGX_Result r) {
        return (r & 0xFFF00000u) != 0xBAD00000u;
    }

    static constexpr uint32_t kNGXFeatureSuperSampling = 1;
    // Exact bit positions from NVIDIA nvsdk_ngx_defs.h (NVSDK_NGX_DLSS_Feature_Flags)
    static constexpr int kDLSSFlagIsHDR         = 1 << 0;
    static constexpr int kDLSSFlagMVLowRes      = 1 << 1;
    static constexpr int kDLSSFlagMVJittered    = 1 << 2;
    static constexpr int kDLSSFlagDepthInverted = 1 << 3;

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
    bool CaptureInputsBeforeEvaluate(
        ID3D12GraphicsCommandList* cmdList,
        const NVSDK_NGX_Handle* handle,
        const NVSDK_NGX_Parameter* params,
        FrameResources& outFrame,
        size_t& outRingSlot);
    void CommitCapturedFrame(
        ID3D12GraphicsCommandList* cmdList,
        const NVSDK_NGX_Parameter* params,
        FrameResources& frame,
        size_t ringSlot);

    bool HookNGXModule(HMODULE ngxModule, const wchar_t* moduleName);

    std::mutex mutex_;
    std::atomic<bool> hooked_{false};
    std::atomic<uint64_t> capturedCount_{0};
    HMODULE ngxModule_ = nullptr;

    PFN_CreateFeature origCreateFeature_ = nullptr;
    PFN_EvaluateFeature origEvaluateFeature_ = nullptr;

    const NVSDK_NGX_Handle* dlssHandle_ = nullptr;
    bool featureDepthInverted_ = true;
    bool featureMvLowRes_ = true;
    bool featureMvJittered_ = false;

    struct PendingCmdFrame {
        ID3D12CommandList* cmdList = nullptr;
        FrameResources frame{};
        uint64_t captureSeq = 0;
    };

    ResourceCapturePool capturePool_;
    std::vector<PendingCmdFrame> pendingByCmdList_;
    FrameResources submittedFrame_{};
    bool hasNewSubmittedFrame_ = false;
    FrameResources latestRecordedFrame_{};
    bool hasLatestRecordedFallback_ = false;
    FrameResources lastValidFrame_{};
    uint32_t consecutiveEmptyPresents_ = 0;
    uint64_t captureSeq_ = 0;
    uint64_t matchedExecCount_ = 0;
    uint64_t directMatchedPresents_ = 0;
    uint64_t emptyPresentCount_ = 0;
    uint64_t droppedPendingCount_ = 0;
    bool loggedSyncSummary_ = false;
};

} // namespace rdr2mod
