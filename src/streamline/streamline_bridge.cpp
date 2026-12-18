#include "streamline/streamline_bridge.h"
#include "core/logger.h"

#include <algorithm>
#include <filesystem>
#include <iterator>
#include <type_traits>
#include <vector>

namespace rdr2mod {

namespace {

void StreamlineLogCallback(sl::LogType type, const char* msg) {
    if (!msg) return;
    switch (type) {
        case sl::LogType::eWarn:
            LOG_WARN("[SL] %s", msg);
            break;
        case sl::LogType::eError:
            LOG_ERROR("[SL] %s", msg);
            break;
        default:
            LOG_INFO("[SL] %s", msg);
            break;
    }
}

sl::DLSSGMode ConvertDlssgMode(DLSSGModeSetting mode) {
    switch (mode) {
        case DLSSGModeSetting::Off:     return sl::DLSSGMode::eOff;
        case DLSSGModeSetting::On:      return sl::DLSSGMode::eOn;
        case DLSSGModeSetting::Auto:    return sl::DLSSGMode::eAuto;
        case DLSSGModeSetting::Dynamic: return sl::DLSSGMode::eDynamic;
    }
    return sl::DLSSGMode::eOff;
}

} // namespace

StreamlineBridge& StreamlineBridge::Instance() {
    static StreamlineBridge instance;
    return instance;
}

StreamlineBridge::~StreamlineBridge() {
    Shutdown();
}

bool StreamlineBridge::LoadAndInit(const std::wstring& gameRootDir) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (status_.initialized) {
        return true;
    }

    const ModConfig cfg = ConfigManager::Instance().GetSnapshot();
    std::filesystem::path pluginDir = std::filesystem::path(gameRootDir) / cfg.streamlineDir;
    std::filesystem::path interposerPath = pluginDir / L"sl.interposer.dll";

    if (!std::filesystem::exists(interposerPath)) {
        interposerPath = std::filesystem::path(gameRootDir) / L"sl.interposer.dll";
        pluginDir = std::filesystem::path(gameRootDir);
    }

    if (!std::filesystem::exists(interposerPath)) {
        LOG_ERROR("sl.interposer.dll not found in '%ls' or '%ls'.",
                  (std::filesystem::path(gameRootDir) / cfg.streamlineDir).c_str(),
                  gameRootDir.c_str());
        return false;
    }

    interposerModule_ = LoadLibraryExW(
        interposerPath.c_str(),
        nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);

    if (!interposerModule_) {
        LOG_ERROR("Failed to load sl.interposer.dll (Win32 error: %lu).", GetLastError());
        return false;
    }

    status_.interposerLoaded = true;
    LOG_INFO("Loaded sl.interposer.dll from '%ls'.", interposerPath.c_str());

    if (!ResolveCoreExports()) {
        LOG_ERROR("Failed to resolve required core Streamline exports from sl.interposer.dll.");
        return false;
    }

    const std::wstring pluginDirStr = pluginDir.wstring();
    const wchar_t* pluginPaths[] = { pluginDirStr.c_str() };

    const sl::Feature requestedFeatures[] = {
        sl::kFeatureDLSS_G,
        sl::kFeatureReflex,
        sl::kFeaturePCL,
    };

    sl::Preferences pref{};
    pref.showConsole = false;
    pref.logLevel = (cfg.logLevel == 0) ? sl::LogLevel::eVerbose : sl::LogLevel::eDefault;
    pref.pathsToPlugins = pluginPaths;
    pref.numPathsToPlugins = 1;
    pref.pathToLogsAndData = gameRootDir.c_str();
    pref.logMessageCallback = &StreamlineLogCallback;
    pref.flags = static_cast<sl::PreferenceFlags>(
        static_cast<uint64_t>(sl::PreferenceFlags::eUseManualHooking) |
        static_cast<uint64_t>(sl::PreferenceFlags::eUseFrameBasedResourceTagging));
    pref.featuresToLoad = requestedFeatures;
    pref.numFeaturesToLoad = static_cast<uint32_t>(std::size(requestedFeatures));
    pref.applicationId = 231313132;
    pref.engine = sl::EngineType::eCustom;
    pref.engineVersion = "RAGE-RDR2";
    pref.renderAPI = sl::RenderAPI::eD3D12;

    LOG_INFO("Calling slInit() (sdkVersion=0x%llX, pluginDir='%ls')...",
             static_cast<unsigned long long>(sl::kSDKVersion),
             pluginDirStr.c_str());

    const sl::Result initRes = fnInit_(pref, sl::kSDKVersion);
    if (initRes != sl::Result::eOk) {
        LOG_ERROR("slInit() failed with sl::Result=%d.", static_cast<int>(initRes));
        return false;
    }

    status_.initialized = true;
    LOG_INFO("Streamline initialized successfully (DX12, DLSS-G + Reflex + PCL).");
    return true;
}

bool StreamlineBridge::ResolveCoreExports() {
    auto loadFn = [this](const char* name, auto& outFn) -> bool {
        outFn = reinterpret_cast<std::remove_reference_t<decltype(outFn)>>(
            GetProcAddress(interposerModule_, name));
        if (!outFn) {
            LOG_ERROR("Missing export '%s' in sl.interposer.dll.", name);
            return false;
        }
        return true;
    };

    bool ok = true;
    ok &= loadFn("slInit", fnInit_);
    ok &= loadFn("slShutdown", fnShutdown_);
    ok &= loadFn("slIsFeatureSupported", fnIsFeatureSupported_);
    ok &= loadFn("slSetD3DDevice", fnSetD3DDevice_);
    ok &= loadFn("slUpgradeInterface", fnUpgradeInterface_);
    ok &= loadFn("slGetNativeInterface", fnGetNativeInterface_);
    ok &= loadFn("slGetNewFrameToken", fnGetNewFrameToken_);
    ok &= loadFn("slSetConstants", fnSetConstants_);
    ok &= loadFn("slSetTagForFrame", fnSetTagForFrame_);
    ok &= loadFn("slGetFeatureFunction", fnGetFeatureFunction_);
    return ok;
}

void StreamlineBridge::ResolveFeatureExports() {
    auto resolveFeature = [this](sl::Feature feat, const char* fnName, auto& outPtr) {
        void* raw = nullptr;
        if (fnGetFeatureFunction_ && fnGetFeatureFunction_(feat, fnName, raw) == sl::Result::eOk && raw) {
            outPtr = reinterpret_cast<std::remove_reference_t<decltype(outPtr)>>(raw);
            LOG_DEBUG("Resolved feature function '%s' for feature %u.", fnName, feat);
        } else {
            outPtr = nullptr;
            LOG_WARN("Could not resolve '%s' for feature %u (plugin missing or unsupported).", fnName, feat);
        }
    };

    if (status_.dlssgSupported) {
        resolveFeature(sl::kFeatureDLSS_G, "slDLSSGSetOptions", fnDLSSGSetOptions_);
        resolveFeature(sl::kFeatureDLSS_G, "slDLSSGGetState", fnDLSSGGetState_);
    }

    if (status_.reflexSupported) {
        resolveFeature(sl::kFeatureReflex, "slReflexSetOptions", fnReflexSetOptions_);
        resolveFeature(sl::kFeatureReflex, "slReflexSleep", fnReflexSleep_);
        resolveFeature(sl::kFeatureReflex, "slReflexGetState", fnReflexGetState_);
    }

    if (status_.pclSupported) {
        resolveFeature(sl::kFeaturePCL, "slPCLSetMarker", fnPCLSetMarker_);
    }
}

bool StreamlineBridge::BindD3D12Device(ID3D12Device* device, IDXGIAdapter* adapter) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!status_.initialized || !device) {
        return false;
    }

    if (boundDevice_ == device) {
        return true;
    }

    LUID luid{};
    sl::AdapterInfo adapterInfo{};
    if (adapter) {
        DXGI_ADAPTER_DESC desc{};
        if (SUCCEEDED(adapter->GetDesc(&desc))) {
            if (desc.VendorId != 0x10DE) {
                LOG_INFO("Skipping non-NVIDIA D3D12 adapter: %ls (Vendor=0x%04X).", desc.Description, desc.VendorId);
                return false;
            }
            luid = desc.AdapterLuid;
            adapterInfo.deviceLUID = reinterpret_cast<uint8_t*>(&luid);
            adapterInfo.deviceLUIDSizeInBytes = sizeof(LUID);
            LOG_INFO("Binding Streamline to NVIDIA D3D12 GPU: %ls (Vendor=0x%04X, Device=0x%04X).",
                     desc.Description, desc.VendorId, desc.DeviceId);
        }
    }

    const sl::Result devRes = fnSetD3DDevice_(device);
    if (devRes != sl::Result::eOk) {
        LOG_ERROR("slSetD3DDevice() failed with sl::Result=%d.", static_cast<int>(devRes));
        return false;
    }
    boundDevice_ = device;

    const auto checkFeature = [this, &adapterInfo](sl::Feature f, const char* label) -> bool {
        const sl::Result r = fnIsFeatureSupported_(f, adapterInfo);
        if (r == sl::Result::eOk) {
            LOG_INFO("Feature %s: SUPPORTED", label);
            return true;
        }
        if (r == sl::Result::eErrorOSDisabledHWS) {
            LOG_WARN("Feature %s: BLOCKED (Hardware-Accelerated GPU Scheduling / HAGS is disabled in Windows!)", label);
        } else {
            LOG_WARN("Feature %s: NOT SUPPORTED (sl::Result=%d)", label, static_cast<int>(r));
        }
        return false;
    };

    status_.dlssgSupported = checkFeature(sl::kFeatureDLSS_G, "DLSS Frame Generation (sl.dlss_g)");
    status_.reflexSupported = checkFeature(sl::kFeatureReflex, "NVIDIA Reflex (sl.reflex)");
    status_.pclSupported = checkFeature(sl::kFeaturePCL, "PC Latency Markers (sl.pcl)");

    ResolveFeatureExports();

    if (fnDLSSGGetState_) {
        sl::DLSSGState state{};
        if (fnDLSSGGetState_(mainViewport_, state, nullptr) == sl::Result::eOk) {
            status_.maxGeneratedFrames = std::max<uint32_t>(1u, state.numFramesToGenerateMax);
            LOG_INFO("DLSS-G capabilities: maxGeneratedFrames=%u (up to %ux MFG).",
                     status_.maxGeneratedFrames, status_.maxGeneratedFrames + 1u);
        }
    }

    return true;
}

bool StreamlineBridge::UpgradeInterface(void** baseInterface) {
    if (!status_.initialized || !fnUpgradeInterface_ || !baseInterface || !*baseInterface) {
        return false;
    }
    return fnUpgradeInterface_(baseInterface) == sl::Result::eOk;
}

bool StreamlineBridge::GetNativeInterface(void* proxyInterface, void** baseInterface) {
    if (!status_.initialized || !fnGetNativeInterface_ || !proxyInterface || !baseInterface) {
        return false;
    }
    return fnGetNativeInterface_(proxyInterface, baseInterface) == sl::Result::eOk;
}

bool StreamlineBridge::EnsureFrameToken(uint32_t frameIndex) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!status_.initialized || !fnGetNewFrameToken_) {
        return false;
    }
    if (currentFrameToken_) {
        return true;
    }
    sl::FrameToken* token = nullptr;
    if (fnGetNewFrameToken_(token, &frameIndex) != sl::Result::eOk || !token) {
        return false;
    }
    currentFrameToken_ = token;
    return true;
}

bool StreamlineBridge::BeginNextFrame(uint32_t nextFrameIndex) {
    sl::FrameToken* token = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!status_.initialized || !fnGetNewFrameToken_) {
            return false;
        }
        if (fnGetNewFrameToken_(token, &nextFrameIndex) != sl::Result::eOk || !token) {
            return false;
        }
        currentFrameToken_ = token;
    }

    if (fnReflexSleep_ && token) {
        const ModConfig cfg = ConfigManager::Instance().GetSnapshot();
        if (cfg.reflexMode != ReflexModeSetting::Off || cfg.dlssgMode != DLSSGModeSetting::Off) {
            fnReflexSleep_(*token);
        }
    }
    return true;
}

void StreamlineBridge::MarkSimulationStart() {
    if (fnPCLSetMarker_ && currentFrameToken_) {
        fnPCLSetMarker_(sl::PCLMarker::eSimulationStart, *currentFrameToken_);
    }
}

void StreamlineBridge::MarkSimulationEnd() {
    if (fnPCLSetMarker_ && currentFrameToken_) {
        fnPCLSetMarker_(sl::PCLMarker::eSimulationEnd, *currentFrameToken_);
    }
}

void StreamlineBridge::MarkRenderSubmitStart() {
    if (fnPCLSetMarker_ && currentFrameToken_) {
        fnPCLSetMarker_(sl::PCLMarker::eRenderSubmitStart, *currentFrameToken_);
    }
}

void StreamlineBridge::MarkRenderSubmitEnd() {
    if (fnPCLSetMarker_ && currentFrameToken_) {
        fnPCLSetMarker_(sl::PCLMarker::eRenderSubmitEnd, *currentFrameToken_);
    }
}

void StreamlineBridge::MarkPresentStart() {
    if (fnPCLSetMarker_ && currentFrameToken_) {
        fnPCLSetMarker_(sl::PCLMarker::ePresentStart, *currentFrameToken_);
    }
}

void StreamlineBridge::MarkPresentEnd() {
    if (fnPCLSetMarker_ && currentFrameToken_) {
        fnPCLSetMarker_(sl::PCLMarker::ePresentEnd, *currentFrameToken_);
    }
}

void StreamlineBridge::PreparePresent(
    ID3D12CommandList* cmdList,
    const FrameResources& resources,
    const sl::Constants& constants,
    uint32_t backbufferWidth,
    uint32_t backbufferHeight,
    DXGI_FORMAT backbufferFormat,
    uint32_t backbufferCount) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!status_.initialized || !currentFrameToken_) {
        return;
    }

    const ModConfig cfg = ConfigManager::Instance().GetSnapshot();
    if (cfg.reflexMode != lastLoggedReflexMode_) {
        lastLoggedReflexMode_ = cfg.reflexMode;
        logNextLatencySample_ = true;
    }

    const bool wantDlssg = (cfg.dlssgMode != DLSSGModeSetting::Off) && status_.dlssgSupported && resources.validThisFrame;
    const uint32_t targetGenFrames = std::clamp(cfg.numFramesToGenerate, 1u, std::max<uint32_t>(1u, status_.maxGeneratedFrames));

    if (wantDlssg && lastAppliedNumGenFrames_ != 0 && targetGenFrames != lastAppliedNumGenFrames_) {
        LOG_INFO("DLSS-G multiplier changed (%ux -> %ux) - flushing DLSS-G temporal history cleanly.",
                 lastAppliedNumGenFrames_ + 1u, targetGenFrames + 1u);
        lastAppliedNumGenFrames_ = targetGenFrames;
        multiplierFlushFrames_ = 3;
        postEnableResetFrames_ = 2;
    }

    const bool flushThisFrame = (multiplierFlushFrames_ > 0);
    if (flushThisFrame) {
        --multiplierFlushFrames_;
    }

    const bool allowDlssg = wantDlssg && !flushThisFrame;
    if (allowDlssg && !wasDlssgActive_) {
        postEnableResetFrames_ = std::max(postEnableResetFrames_, 2u);
    }

    sl::Constants effectiveConstants = constants;
    if (flushThisFrame || postEnableResetFrames_ > 0) {
        effectiveConstants.reset = sl::Boolean::eTrue;
        if (allowDlssg && postEnableResetFrames_ > 0) {
            --postEnableResetFrames_;
        }
    }

    if (fnSetConstants_) {
        const sl::Result constRes = fnSetConstants_(effectiveConstants, *currentFrameToken_, mainViewport_);
        if (constRes != sl::Result::eOk) {
            LOG_DEBUG("slSetConstants returned %d.", static_cast<int>(constRes));
        }
    }

    if (fnSetTagForFrame_ && resources.validThisFrame) {
        std::vector<sl::Resource> ownedResources;
        std::vector<sl::ResourceTag> tags;
        ownedResources.reserve(3);
        tags.reserve(3);

        const uint32_t activeW = resources.renderWidth  > 0 ? resources.renderWidth  : resources.mvecWidth;
        const uint32_t activeH = resources.renderHeight > 0 ? resources.renderHeight : resources.mvecHeight;

        if (resources.depth) {
            sl::Resource r{};
            r.type = sl::ResourceType::eTex2d;
            r.native = resources.depth;
            r.state = static_cast<uint32_t>(resources.depthState);
            r.width = resources.depthWidth;
            r.height = resources.depthHeight;
            r.nativeFormat = static_cast<uint32_t>(resources.depthFormat);
            r.mipLevels = 1;
            r.arrayLayers = 1;
            ownedResources.push_back(r);
            const uint32_t extW = (activeW > 0 && activeW <= resources.depthWidth) ? activeW : resources.depthWidth;
            const uint32_t extH = (activeH > 0 && activeH <= resources.depthHeight) ? activeH : resources.depthHeight;
            sl::Extent ext{resources.depthSubrectTop, resources.depthSubrectLeft, extW, extH};
            tags.emplace_back(&ownedResources.back(), sl::kBufferTypeDepth, sl::ResourceLifecycle::eValidUntilPresent, &ext);
        }

        if (resources.motionVectors) {
            sl::Resource r{};
            r.type = sl::ResourceType::eTex2d;
            r.native = resources.motionVectors;
            r.state = static_cast<uint32_t>(resources.mvecState);
            r.width = resources.mvecWidth;
            r.height = resources.mvecHeight;
            r.nativeFormat = static_cast<uint32_t>(resources.mvecFormat);
            r.mipLevels = 1;
            r.arrayLayers = 1;
            ownedResources.push_back(r);
            const uint32_t extW = (activeW > 0 && activeW <= resources.mvecWidth) ? activeW : resources.mvecWidth;
            const uint32_t extH = (activeH > 0 && activeH <= resources.mvecHeight) ? activeH : resources.mvecHeight;
            sl::Extent ext{resources.mvecSubrectTop, resources.mvecSubrectLeft, extW, extH};
            tags.emplace_back(&ownedResources.back(), sl::kBufferTypeMotionVectors, sl::ResourceLifecycle::eValidUntilPresent, &ext);
        }

        const bool hudlessFormatMatches = (resources.hudlessFormat == backbufferFormat);
        static bool s_loggedHudlessSkip = false;
        if (cfg.enableHudlessCapture && resources.hudlessColor && hudlessFormatMatches) {
            sl::Resource r{};
            r.type = sl::ResourceType::eTex2d;
            r.native = resources.hudlessColor;
            r.state = static_cast<uint32_t>(resources.hudlessState);
            r.width = resources.hudlessWidth;
            r.height = resources.hudlessHeight;
            r.nativeFormat = static_cast<uint32_t>(resources.hudlessFormat);
            r.mipLevels = 1;
            r.arrayLayers = 1;
            ownedResources.push_back(r);
            sl::Extent ext{0, 0, resources.hudlessWidth, resources.hudlessHeight};
            tags.emplace_back(&ownedResources.back(), sl::kBufferTypeHUDLessColor, sl::ResourceLifecycle::eValidUntilPresent, &ext);
        } else if (cfg.enableHudlessCapture && resources.hudlessColor && !hudlessFormatMatches && !s_loggedHudlessSkip) {
            s_loggedHudlessSkip = true;
            LOG_INFO(
                "Skipping pre-tonemap HUDLessColor tag (DLSS Output fmt=%d != Backbuffer fmt=%d) "
                "to prevent crosshair/HUD color-space mismatch artifacts.",
                static_cast<int>(resources.hudlessFormat),
                static_cast<int>(backbufferFormat));
        }

        if (!tags.empty()) {
            (void)cmdList;
            fnSetTagForFrame_(
                *currentFrameToken_,
                mainViewport_,
                tags.data(),
                static_cast<uint32_t>(tags.size()),
                nullptr);
        }
    }

    ApplyReflexOptions(cfg, allowDlssg);
    ApplyDLSSGOptions(cfg, resources, backbufferWidth, backbufferHeight, backbufferFormat, backbufferCount, allowDlssg, flushThisFrame);
    wasDlssgActive_ = status_.dlssgCurrentlyActive;
}

void StreamlineBridge::ApplyReflexOptions(const ModConfig& cfg, bool dlssgWillRun) {
    if (!fnReflexSetOptions_) {
        return;
    }

    sl::ReflexOptions opts{};
    if (dlssgWillRun) {
        opts.mode = (cfg.reflexMode == ReflexModeSetting::LowLatencyWithBoost)
                        ? sl::ReflexMode::eLowLatencyWithBoost
                        : sl::ReflexMode::eLowLatency;
    } else {
        switch (cfg.reflexMode) {
            case ReflexModeSetting::Off:
                opts.mode = sl::ReflexMode::eOff;
                break;
            case ReflexModeSetting::LowLatency:
                opts.mode = sl::ReflexMode::eLowLatency;
                break;
            case ReflexModeSetting::LowLatencyWithBoost:
                opts.mode = sl::ReflexMode::eLowLatencyWithBoost;
                break;
        }
    }

    opts.frameLimitUs = (cfg.reflexFpsCap > 0) ? (1000000u / cfg.reflexFpsCap) : 0u;
    opts.useMarkersToOptimize = true;
    fnReflexSetOptions_(opts);
}

void StreamlineBridge::ApplyDLSSGOptions(
    const ModConfig& cfg,
    const FrameResources& res,
    uint32_t backbufferWidth,
    uint32_t backbufferHeight,
    DXGI_FORMAT backbufferFormat,
    uint32_t backbufferCount,
    bool allowDlssg,
    bool releaseResourcesOnFlush) {
    if (!fnDLSSGSetOptions_) {
        status_.dlssgCurrentlyActive = false;
        status_.activeGeneratedFrames = 0;
        return;
    }

    sl::DLSSGOptions opts{};
    if (allowDlssg) {
        opts.mode = ConvertDlssgMode(cfg.dlssgMode);
        opts.numFramesToGenerate = std::clamp(cfg.numFramesToGenerate, 1u, status_.maxGeneratedFrames);
    } else {
        opts.mode = sl::DLSSGMode::eOff;
        opts.numFramesToGenerate = 1;
    }

    // Normally retain VRAM resources across brief menu pauses, but release them cleanly
    // during an F10 multiplier flush so stale optical-flow / swapchain history is destroyed.
    uint32_t flags = releaseResourcesOnFlush ? 0u : static_cast<uint32_t>(sl::DLSSGFlags::eRetainResourcesWhenOff);
    if (cfg.disableDuringLoadingOrMenus) {
        flags |= static_cast<uint32_t>(sl::DLSSGFlags::eEnableFullscreenMenuDetection);
    }
    const uint32_t mvW = res.renderWidth  > 0 ? res.renderWidth  : (res.mvecWidth  ? res.mvecWidth  : backbufferWidth);
    const uint32_t mvH = res.renderHeight > 0 ? res.renderHeight : (res.mvecHeight ? res.mvecHeight : backbufferHeight);

    opts.flags = static_cast<sl::DLSSGFlags>(flags);
    opts.numBackBuffers = backbufferCount;
    opts.colorWidth = backbufferWidth;
    opts.colorHeight = backbufferHeight;
    opts.colorBufferFormat = static_cast<uint32_t>(backbufferFormat);
    opts.mvecDepthWidth = mvW;
    opts.mvecDepthHeight = mvH;
    opts.mvecBufferFormat = static_cast<uint32_t>(res.mvecFormat);
    opts.depthBufferFormat = static_cast<uint32_t>(res.depthFormat);

    const sl::Result r = fnDLSSGSetOptions_(mainViewport_, opts);
    status_.dlssgCurrentlyActive = allowDlssg && (r == sl::Result::eOk);
    status_.activeGeneratedFrames = status_.dlssgCurrentlyActive ? opts.numFramesToGenerate : 0;
    if (status_.dlssgCurrentlyActive) {
        lastAppliedNumGenFrames_ = opts.numFramesToGenerate;
    }

    uint32_t presented = 1;
    if (status_.dlssgCurrentlyActive) {
        presented = 1u + status_.activeGeneratedFrames;
        if (fnDLSSGGetState_) {
            sl::DLSSGState state{};
            if (fnDLSSGGetState_(mainViewport_, state, nullptr) == sl::Result::eOk &&
                state.numFramesActuallyPresented >= 1u) {
                presented = state.numFramesActuallyPresented;
            }
        }
    }
    status_.framesPresentedPerNative = presented;
}

StreamlineRuntimeStatus StreamlineBridge::GetStatus() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

float StreamlineBridge::QueryAveragePcLatencyMs() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!status_.initialized || !fnReflexGetState_) {
        return -1.0f;
    }

    sl::ReflexState state{};
    if (fnReflexGetState_(state) != sl::Result::eOk || !state.latencyReportAvailable) {
        return -1.0f;
    }

    double sumTotalUs = 0.0;
    double sumSimToGpuUs = 0.0;
    double sumGpuActiveUs = 0.0;
    double sumOsQueueUs = 0.0;
    double sumPresDurUs = 0.0;
    uint32_t validCount = 0;

    for (const auto& r : state.frameReport) {
        const uint64_t finishUs = std::max(r.gpuRenderEndTime, r.presentEndTime);
        if (finishUs == 0) {
            continue;
        }

        uint64_t startUs = 0;
        auto considerStart = [&](uint64_t ts) {
            if (ts > 0 && ts < finishUs) {
                if (startUs == 0 || ts < startUs) {
                    startUs = ts;
                }
            }
        };

        considerStart(r.simStartTime);
        considerStart(r.renderSubmitStartTime);
        considerStart(r.driverStartTime);
        considerStart(r.osRenderQueueStartTime);
        considerStart(r.gpuRenderStartTime);

        if (startUs == 0) {
            continue;
        }

        uint64_t totalUs = finishUs - startUs;
        if (r.gpuActiveRenderTimeUs > 0 && totalUs < static_cast<uint64_t>(r.gpuActiveRenderTimeUs)) {
            totalUs = static_cast<uint64_t>(r.gpuActiveRenderTimeUs);
        }

        // Ignore loading-screen or Alt-Tab stalls (> 2 s)
        if (totalUs >= 2000000ULL) {
            continue;
        }

        sumTotalUs += static_cast<double>(totalUs);
        if (r.simStartTime > 0 && r.gpuRenderEndTime > r.simStartTime) {
            sumSimToGpuUs += static_cast<double>(r.gpuRenderEndTime - r.simStartTime);
        }
        sumGpuActiveUs += static_cast<double>(r.gpuActiveRenderTimeUs);
        if (r.osRenderQueueStartTime > 0 && r.osRenderQueueEndTime > r.osRenderQueueStartTime) {
            sumOsQueueUs += static_cast<double>(r.osRenderQueueEndTime - r.osRenderQueueStartTime);
        }
        if (r.presentStartTime > 0 && r.presentEndTime > r.presentStartTime) {
            sumPresDurUs += static_cast<double>(r.presentEndTime - r.presentStartTime);
        }
        ++validCount;
    }

    if (validCount == 0) {
        return -1.0f;
    }

    const double inv = 1.0 / (static_cast<double>(validCount) * 1000.0);
    const float avgTotalMs = static_cast<float>(sumTotalUs * inv);

    if (logNextLatencySample_ && validCount >= 16) {
        logNextLatencySample_ = false;
        LOG_INFO(
            "Reflex latency breakdown (%u frames): avgPC=%.2fms, sim->gpuEnd=%.2fms, "
            "gpuActive=%.2fms, osQueue=%.2fms, presentBlock=%.2fms (FG=%d).",
            validCount,
            avgTotalMs,
            static_cast<float>(sumSimToGpuUs * inv),
            static_cast<float>(sumGpuActiveUs * inv),
            static_cast<float>(sumOsQueueUs * inv),
            static_cast<float>(sumPresDurUs * inv),
            status_.dlssgCurrentlyActive ? 1 : 0);
    }

    return avgTotalMs;
}

void StreamlineBridge::Shutdown() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (status_.initialized && fnShutdown_) {
        LOG_INFO("Shutting down Streamline...");
        fnShutdown_();
    }
    status_ = {};
    boundDevice_ = nullptr;
    currentFrameToken_ = nullptr;
    if (interposerModule_) {
        FreeLibrary(interposerModule_);
        interposerModule_ = nullptr;
    }
}

} // namespace rdr2mod
