#pragma once

#include "core/config.h"
#include "streamline/sl_abi_compat.h"

#include <d3d12.h>
#include <dxgi1_6.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

namespace rdr2mod {

struct FrameResources {
    ID3D12Resource* depth = nullptr;
    D3D12_RESOURCE_STATES depthState = D3D12_RESOURCE_STATE_COMMON;
    DXGI_FORMAT depthFormat = DXGI_FORMAT_UNKNOWN;
    uint32_t depthWidth = 0;
    uint32_t depthHeight = 0;
    uint32_t depthSubrectLeft = 0;
    uint32_t depthSubrectTop = 0;

    ID3D12Resource* motionVectors = nullptr;
    D3D12_RESOURCE_STATES mvecState = D3D12_RESOURCE_STATE_COMMON;
    DXGI_FORMAT mvecFormat = DXGI_FORMAT_UNKNOWN;
    uint32_t mvecWidth = 0;
    uint32_t mvecHeight = 0;
    uint32_t mvecSubrectLeft = 0;
    uint32_t mvecSubrectTop = 0;

    // Active DLSS internal render dimensions (e.g. 2560x1440 for 4K DLSS Quality)
    uint32_t renderWidth = 0;
    uint32_t renderHeight = 0;

    ID3D12Resource* hudlessColor = nullptr;
    D3D12_RESOURCE_STATES hudlessState = D3D12_RESOURCE_STATE_COMMON;
    DXGI_FORMAT hudlessFormat = DXGI_FORMAT_UNKNOWN;
    uint32_t hudlessWidth = 0;
    uint32_t hudlessHeight = 0;

    float jitterX = 0.0f;
    float jitterY = 0.0f;
    float mvScaleX = 1.0f;
    float mvScaleY = 1.0f;
    bool reset = false;
    bool depthInverted = true;
    bool mvLowRes = true;
    bool mvJittered = false;
    bool validThisFrame = false;
};

struct StreamlineRuntimeStatus {
    bool interposerLoaded = false;
    bool initialized = false;
    bool dlssgSupported = false;
    bool reflexSupported = false;
    bool pclSupported = false;
    bool latewarpSupported = false;
    uint32_t maxGeneratedFrames = 1;
    uint32_t activeGeneratedFrames = 0;
    bool dlssgCurrentlyActive = false;
    bool latewarpCurrentlyActive = false;
};

class StreamlineBridge {
public:
    static StreamlineBridge& Instance();

    bool LoadAndInit(const std::wstring& gameRootDir);
    void Shutdown();

    bool BindD3D12Device(ID3D12Device* device, IDXGIAdapter* adapter);
    bool UpgradeInterface(void** baseInterface);
    bool GetNativeInterface(void* proxyInterface, void** baseInterface);

    // Per-frame orchestration
    bool EnsureFrameToken(uint32_t frameIndex);
    bool BeginNextFrame(uint32_t nextFrameIndex);
    void MarkSimulationStart();
    void MarkSimulationEnd();
    void MarkInputSample();
    void MarkRenderSubmitStart();
    void MarkRenderSubmitEnd();

    // Called from Present hook before original Present
    void PreparePresent(
        ID3D12CommandList* cmdList,
        const FrameResources& resources,
        const sl::Constants& constants,
        const sl::LatewarpOptions& latewarpOpts,
        uint32_t backbufferWidth,
        uint32_t backbufferHeight,
        DXGI_FORMAT backbufferFormat,
        uint32_t backbufferCount);

    void MarkPresentStart();
    void MarkPresentEnd();

    // Direct access to sl.interposer.dll DXGI/D3D12 proxy exports if available
    HMODULE GetInterposerModule() const { return interposerModule_; }
    StreamlineRuntimeStatus GetStatus() const;

private:
    StreamlineBridge() = default;
    ~StreamlineBridge();

    bool ResolveCoreExports();
    void ResolveFeatureExports();
    void ApplyReflexOptions(const ModConfig& cfg, bool dlssgWillRun);
    void ApplyLatewarpOptions(const ModConfig& cfg, const sl::LatewarpOptions& opts, bool dlssgWillRun);
    void ApplyDLSSGOptions(
        const ModConfig& cfg,
        const FrameResources& res,
        uint32_t backbufferWidth,
        uint32_t backbufferHeight,
        DXGI_FORMAT backbufferFormat,
        uint32_t backbufferCount,
        bool allowDlssg);

    // Core Streamline function pointer types
    using PFun_slInit = sl::Result (*)(const sl::Preferences&, uint64_t);
    using PFun_slShutdown = sl::Result (*)();
    using PFun_slIsFeatureSupported = sl::Result (*)(sl::Feature, const sl::AdapterInfo&);
    using PFun_slSetD3DDevice = sl::Result (*)(void*);
    using PFun_slUpgradeInterface = sl::Result (*)(void**);
    using PFun_slGetNativeInterface = sl::Result (*)(void*, void**);
    using PFun_slGetNewFrameToken = sl::Result (*)(sl::FrameToken*&, const uint32_t*);
    using PFun_slSetConstants = sl::Result (*)(const sl::Constants&, const sl::FrameToken&, const sl::ViewportHandle&);
    using PFun_slSetTagForFrame = sl::Result (*)(const sl::FrameToken&, const sl::ViewportHandle&, const sl::ResourceTag*, uint32_t, void*);
    using PFun_slGetFeatureFunction = sl::Result (*)(sl::Feature, const char*, void*&);

    // Feature plugin function pointers
    using PFun_slDLSSGSetOptions = sl::Result (*)(const sl::ViewportHandle&, const sl::DLSSGOptions&);
    using PFun_slDLSSGGetState = sl::Result (*)(const sl::ViewportHandle&, sl::DLSSGState&, const sl::DLSSGOptions*);
    using PFun_slReflexSetOptions = sl::Result (*)(const sl::ReflexOptions&);
    using PFun_slReflexSleep = sl::Result (*)(const sl::FrameToken&);
    using PFun_slReflexGetState = sl::Result (*)(sl::ReflexState&);
    using PFun_slPCLSetMarker = sl::Result (*)(sl::PCLMarker, const sl::FrameToken&);
    using PFun_slLatewarpSetOptions = sl::Result (*)(const sl::ViewportHandle&, const sl::LatewarpOptions&);
    using PFun_slLatewarpGetState = sl::Result (*)(const sl::ViewportHandle&, sl::LatewarpState&);

    mutable std::mutex mutex_;
    HMODULE interposerModule_ = nullptr;
    ID3D12Device* boundDevice_ = nullptr;
    StreamlineRuntimeStatus status_{};
    sl::FrameToken* currentFrameToken_ = nullptr;
    std::atomic<bool> inputMarkedThisFrame_{false};
    sl::ViewportHandle mainViewport_{0};

    // Core pointers
    PFun_slInit fnInit_ = nullptr;
    PFun_slShutdown fnShutdown_ = nullptr;
    PFun_slIsFeatureSupported fnIsFeatureSupported_ = nullptr;
    PFun_slSetD3DDevice fnSetD3DDevice_ = nullptr;
    PFun_slUpgradeInterface fnUpgradeInterface_ = nullptr;
    PFun_slGetNativeInterface fnGetNativeInterface_ = nullptr;
    PFun_slGetNewFrameToken fnGetNewFrameToken_ = nullptr;
    PFun_slSetConstants fnSetConstants_ = nullptr;
    PFun_slSetTagForFrame fnSetTagForFrame_ = nullptr;
    PFun_slGetFeatureFunction fnGetFeatureFunction_ = nullptr;

    // Feature pointers
    PFun_slDLSSGSetOptions fnDLSSGSetOptions_ = nullptr;
    PFun_slDLSSGGetState fnDLSSGGetState_ = nullptr;
    PFun_slReflexSetOptions fnReflexSetOptions_ = nullptr;
    PFun_slReflexSleep fnReflexSleep_ = nullptr;
    PFun_slReflexGetState fnReflexGetState_ = nullptr;
    PFun_slPCLSetMarker fnPCLSetMarker_ = nullptr;
    PFun_slLatewarpSetOptions fnLatewarpSetOptions_ = nullptr;
    PFun_slLatewarpGetState fnLatewarpGetState_ = nullptr;
};

} // namespace rdr2mod
