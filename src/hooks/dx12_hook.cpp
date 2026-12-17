#include "hooks/dx12_hook.h"
#include "hooks/ngx_interceptor.h"
#include "core/config.h"
#include "core/hotkeys.h"
#include "core/logger.h"
#include "camera/camera_bridge.h"
#include "streamline/streamline_bridge.h"
#include "ui/osd_overlay.h"

#if defined(RDR2_HAS_MINHOOK) && RDR2_HAS_MINHOOK
#include <MinHook.h>
#endif

#include <wrl/client.h>
#include <algorithm>

namespace rdr2mod {

namespace {

thread_local bool g_inPresent = false;

// Standard COM vtable indices for DXGI / D3D12 interfaces
constexpr size_t kVTableIdx_IDXGIFactory_CreateSwapChain         = 10;
constexpr size_t kVTableIdx_IDXGIFactory2_CreateSwapChainForHwnd = 15;
constexpr size_t kVTableIdx_IDXGISwapChain_Present               = 8;
constexpr size_t kVTableIdx_IDXGISwapChain_ResizeBuffers         = 13;
constexpr size_t kVTableIdx_IDXGISwapChain1_Present1             = 22;
constexpr size_t kVTableIdx_ID3D12CommandQueue_ExecuteCmdLists   = 10;

void* GetVTableEntry(void* comObj, size_t index) {
    if (!comObj) return nullptr;
    auto** vtable = *reinterpret_cast<void***>(comObj);
    return vtable ? vtable[index] : nullptr;
}

} // namespace

DX12Hook& DX12Hook::Instance() {
    static DX12Hook instance;
    return instance;
}

bool DX12Hook::Install() {
    if (installed_.exchange(true)) {
        return true;
    }

#if defined(RDR2_HAS_MINHOOK) && RDR2_HAS_MINHOOK
#if !defined(RDR2_BUILD_AS_DXGI_PROXY) || !RDR2_BUILD_AS_DXGI_PROXY
    HMODULE dxgiMod = GetModuleHandleW(L"dxgi.dll");
    if (!dxgiMod) {
        dxgiMod = LoadLibraryW(L"dxgi.dll");
    }
    if (dxgiMod) {
        if (void* f1 = reinterpret_cast<void*>(GetProcAddress(dxgiMod, "CreateDXGIFactory1"))) {
            if (MH_CreateHook(f1, &Hooked_CreateDXGIFactory1, reinterpret_cast<void**>(&origCreateDXGIFactory1_)) == MH_OK) {
                MH_EnableHook(f1);
            }
        }
        if (void* f2 = reinterpret_cast<void*>(GetProcAddress(dxgiMod, "CreateDXGIFactory2"))) {
            if (MH_CreateHook(f2, &Hooked_CreateDXGIFactory2, reinterpret_cast<void**>(&origCreateDXGIFactory2_)) == MH_OK) {
                MH_EnableHook(f2);
            }
        }
        LOG_INFO("ASI mode: hooked dxgi.dll!CreateDXGIFactory1/2.");
    }
#endif

    HMODULE d3d12Mod = GetModuleHandleW(L"d3d12.dll");
    if (!d3d12Mod) {
        d3d12Mod = LoadLibraryW(L"d3d12.dll");
    }

    if (d3d12Mod) {
        void* createDev = reinterpret_cast<void*>(GetProcAddress(d3d12Mod, "D3D12CreateDevice"));
        if (createDev) {
            if (MH_CreateHook(createDev, &Hooked_D3D12CreateDevice, reinterpret_cast<void**>(&origD3D12CreateDevice_)) == MH_OK) {
                MH_EnableHook(createDev);
                LOG_INFO("Hooked d3d12.dll!D3D12CreateDevice.");
            } else {
                LOG_ERROR("Failed to hook d3d12.dll!D3D12CreateDevice.");
            }
        }
    } else {
        LOG_ERROR("Could not locate d3d12.dll. Ensure RDR2 is configured to use DirectX 12!");
    }
#else
    LOG_WARN("MinHook disabled; DX12 hooks inactive.");
#endif

    return true;
}

void DX12Hook::Shutdown() {
    std::lock_guard<std::mutex> lock(mutex_);
    installed_.store(false);
    device_ = nullptr;
    directQueue_ = nullptr;
    lastDirectCmdList_ = nullptr;
}

void DX12Hook::OnFactoryCreated(REFIID /*riid*/, void** ppFactory) {
    if (!ppFactory || !*ppFactory) {
        return;
    }

    // Upgrade the DXGI factory via Streamline so DLSS-G can interpose swapchains cleanly.
    if (StreamlineBridge::Instance().UpgradeInterface(ppFactory)) {
        LOG_DEBUG("Upgraded IDXGIFactory via Streamline.");
    }

    IUnknown* unk = static_cast<IUnknown*>(*ppFactory);
    Microsoft::WRL::ComPtr<IDXGIFactory2> factory2;
    if (SUCCEEDED(unk->QueryInterface(IID_PPV_ARGS(&factory2))) && factory2) {
        HookFactoryVtable(factory2.Get());
    }
}

void DX12Hook::HookFactoryVtable(IDXGIFactory2* factory) {
    if (!factory || factoryHooked_.exchange(true)) {
        return;
    }

#if defined(RDR2_HAS_MINHOOK) && RDR2_HAS_MINHOOK
    void* targetLegacy = GetVTableEntry(factory, kVTableIdx_IDXGIFactory_CreateSwapChain);
    if (targetLegacy && MH_CreateHook(targetLegacy, &Hooked_CreateSwapChain, reinterpret_cast<void**>(&origCreateSwapChain_)) == MH_OK) {
        MH_EnableHook(targetLegacy);
        LOG_INFO("Hooked IDXGIFactory::CreateSwapChain.");
    }

    void* targetHwnd = GetVTableEntry(factory, kVTableIdx_IDXGIFactory2_CreateSwapChainForHwnd);
    if (targetHwnd && MH_CreateHook(targetHwnd, &Hooked_CreateSwapChainForHwnd, reinterpret_cast<void**>(&origCreateSwapChainForHwnd_)) == MH_OK) {
        MH_EnableHook(targetHwnd);
        LOG_INFO("Hooked IDXGIFactory2::CreateSwapChainForHwnd.");
    }
#endif
}

void DX12Hook::HookSwapChainVtable(IDXGISwapChain* swapChain) {
    if (!swapChain || swapChainHooked_.exchange(true)) {
        return;
    }

#if defined(RDR2_HAS_MINHOOK) && RDR2_HAS_MINHOOK
    void* pPresent = GetVTableEntry(swapChain, kVTableIdx_IDXGISwapChain_Present);
    void* pResize = GetVTableEntry(swapChain, kVTableIdx_IDXGISwapChain_ResizeBuffers);

    if (pPresent && MH_CreateHook(pPresent, &Hooked_Present, reinterpret_cast<void**>(&origPresent_)) == MH_OK) {
        MH_EnableHook(pPresent);
    }
    if (pResize && MH_CreateHook(pResize, &Hooked_ResizeBuffers, reinterpret_cast<void**>(&origResizeBuffers_)) == MH_OK) {
        MH_EnableHook(pResize);
    }

    Microsoft::WRL::ComPtr<IDXGISwapChain1> sc1;
    if (SUCCEEDED(swapChain->QueryInterface(IID_PPV_ARGS(&sc1))) && sc1) {
        void* pPresent1 = GetVTableEntry(sc1.Get(), kVTableIdx_IDXGISwapChain1_Present1);
        if (pPresent1 && MH_CreateHook(pPresent1, &Hooked_Present1, reinterpret_cast<void**>(&origPresent1_)) == MH_OK) {
            MH_EnableHook(pPresent1);
        }
    }
    LOG_INFO("Hooked IDXGISwapChain Present / Present1 / ResizeBuffers.");
#endif
}

void DX12Hook::HookCommandQueueVtable(ID3D12CommandQueue* queue) {
    if (!queue || queueHooked_.exchange(true)) {
        return;
    }

#if defined(RDR2_HAS_MINHOOK) && RDR2_HAS_MINHOOK
    void* pExec = GetVTableEntry(queue, kVTableIdx_ID3D12CommandQueue_ExecuteCmdLists);
    if (pExec && MH_CreateHook(pExec, &Hooked_ExecuteCommandLists, reinterpret_cast<void**>(&origExecuteCommandLists_)) == MH_OK) {
        MH_EnableHook(pExec);
        LOG_INFO("Hooked ID3D12CommandQueue::ExecuteCommandLists for PCL render-submit markers.");
    }
#endif
}

HRESULT WINAPI DX12Hook::Hooked_CreateDXGIFactory1(REFIID riid, void** ppFactory) {
    auto& self = Instance();
    const HRESULT hr = self.origCreateDXGIFactory1_(riid, ppFactory);
    if (SUCCEEDED(hr) && ppFactory && *ppFactory) {
        self.OnFactoryCreated(riid, ppFactory);
    }
    return hr;
}

HRESULT WINAPI DX12Hook::Hooked_CreateDXGIFactory2(UINT Flags, REFIID riid, void** ppFactory) {
    auto& self = Instance();
    const HRESULT hr = self.origCreateDXGIFactory2_(Flags, riid, ppFactory);
    if (SUCCEEDED(hr) && ppFactory && *ppFactory) {
        self.OnFactoryCreated(riid, ppFactory);
    }
    return hr;
}

HRESULT WINAPI DX12Hook::Hooked_D3D12CreateDevice(
    IUnknown* pAdapter,
    D3D_FEATURE_LEVEL MinimumFeatureLevel,
    REFIID riid,
    void** ppDevice) {
    auto& self = Instance();
    const HRESULT hr = self.origD3D12CreateDevice_(pAdapter, MinimumFeatureLevel, riid, ppDevice);

    if (SUCCEEDED(hr) && ppDevice && *ppDevice) {
        IUnknown* unk = static_cast<IUnknown*>(*ppDevice);
        Microsoft::WRL::ComPtr<ID3D12Device> d3d12Dev;
        if (SUCCEEDED(unk->QueryInterface(IID_PPV_ARGS(&d3d12Dev))) && d3d12Dev) {
            Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
            if (pAdapter) {
                pAdapter->QueryInterface(IID_PPV_ARGS(&adapter));
            }

            if (StreamlineBridge::Instance().BindD3D12Device(d3d12Dev.Get(), adapter.Get())) {
                {
                    std::lock_guard<std::mutex> lock(self.mutex_);
                    self.device_ = d3d12Dev.Get();
                }
                StreamlineBridge::Instance().UpgradeInterface(ppDevice);
            }
        }
    }

    return hr;
}

void DX12Hook::OnSwapChainCreated(
    IUnknown* pDevice,
    HWND hWnd,
    uint32_t width,
    uint32_t height,
    uint32_t bufferCount,
    DXGI_FORMAT format,
    IDXGISwapChain** ppSwapChain) {
    if (pDevice) {
        Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
        if (SUCCEEDED(pDevice->QueryInterface(IID_PPV_ARGS(&queue))) && queue) {
            if (queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
                directQueue_ = queue.Get();
                HookCommandQueueVtable(queue.Get());
            }
        }
    }

    if (!ppSwapChain || !*ppSwapChain) {
        return;
    }

    if (hWnd) {
        gameHwnd_.store(hWnd);
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        backbufferWidth_ = width;
        backbufferHeight_ = height;
        backbufferCount_ = bufferCount > 0 ? bufferCount : 2;
        backbufferFormat_ = format;
        LOG_INFO("SwapChain created: %ux%u, buffers=%u, format=%d, HWND=%p.",
                 width, height, bufferCount, static_cast<int>(format), hWnd);
    }

    // Upgrade swapchain only if not already wrapped by Streamline's proxy factory
    void* nativeSc = nullptr;
    if (!StreamlineBridge::Instance().GetNativeInterface(*ppSwapChain, &nativeSc) || !nativeSc) {
        void* scPtr = *ppSwapChain;
        if (StreamlineBridge::Instance().UpgradeInterface(&scPtr)) {
            *ppSwapChain = static_cast<IDXGISwapChain*>(scPtr);
            LOG_INFO("Upgraded IDXGISwapChain via Streamline.");
        }
    } else {
        LOG_INFO("IDXGISwapChain is already a Streamline proxy swapchain.");
    }

    HookSwapChainVtable(*ppSwapChain);
    if (hWnd) {
        OsdOverlay::Instance().AttachToGameWindow(hWnd);
        OsdOverlay::Instance().ShowNotification("Active (DX12)");
    }
}

HRESULT STDMETHODCALLTYPE DX12Hook::Hooked_CreateSwapChain(
    IDXGIFactory* selfFactory,
    IUnknown* pDevice,
    DXGI_SWAP_CHAIN_DESC* pDesc,
    IDXGISwapChain** ppSwapChain) {
    auto& self = Instance();
    const HRESULT hr = self.origCreateSwapChain_(selfFactory, pDevice, pDesc, ppSwapChain);
    if (SUCCEEDED(hr) && ppSwapChain && *ppSwapChain) {
        HWND hwnd = pDesc ? pDesc->OutputWindow : nullptr;
        uint32_t w = pDesc ? pDesc->BufferDesc.Width : 0;
        uint32_t h = pDesc ? pDesc->BufferDesc.Height : 0;
        uint32_t count = pDesc ? pDesc->BufferCount : 2;
        DXGI_FORMAT fmt = pDesc ? pDesc->BufferDesc.Format : DXGI_FORMAT_R8G8B8A8_UNORM;
        self.OnSwapChainCreated(pDevice, hwnd, w, h, count, fmt, ppSwapChain);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE DX12Hook::Hooked_CreateSwapChainForHwnd(
    IDXGIFactory2* selfFactory,
    IUnknown* pDevice,
    HWND hWnd,
    const DXGI_SWAP_CHAIN_DESC1* pDesc,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc,
    IDXGIOutput* pRestrictToOutput,
    IDXGISwapChain1** ppSwapChain) {
    auto& self = Instance();

    const HRESULT hr = self.origCreateSwapChainForHwnd_(
        selfFactory, pDevice, hWnd, pDesc, pFullscreenDesc, pRestrictToOutput, ppSwapChain);

    if (SUCCEEDED(hr) && ppSwapChain && *ppSwapChain) {
        IDXGISwapChain* baseSc = *ppSwapChain;
        uint32_t w = pDesc ? pDesc->Width : 0;
        uint32_t h = pDesc ? pDesc->Height : 0;
        uint32_t count = pDesc ? pDesc->BufferCount : 2;
        DXGI_FORMAT fmt = pDesc ? pDesc->Format : DXGI_FORMAT_R8G8B8A8_UNORM;
        self.OnSwapChainCreated(pDevice, hWnd, w, h, count, fmt, &baseSc);
        *ppSwapChain = static_cast<IDXGISwapChain1*>(baseSc);
    }

    return hr;
}

bool DX12Hook::IsGameWindowFocused() const {
    const HWND gameWnd = gameHwnd_.load();
    if (!gameWnd) {
        return true;
    }
    if (IsIconic(gameWnd)) {
        return false;
    }
    const HWND fg = GetForegroundWindow();
    if (!fg) {
        return false;
    }
    if (fg == gameWnd) {
        return true;
    }
    DWORD fgPid = 0;
    GetWindowThreadProcessId(fg, &fgPid);
    return fgPid == GetCurrentProcessId();
}

void STDMETHODCALLTYPE DX12Hook::Hooked_ExecuteCommandLists(
    ID3D12CommandQueue* selfQueue,
    UINT numCommandLists,
    ID3D12CommandList* const* ppCommandLists) {
    auto& self = Instance();
    const bool isDirect = (selfQueue == self.directQueue_);
    // Ignore Streamline's internal command lists submitted while inside Present() so they
    // never overwrite our per-frame PCL RenderSubmit markers or GPU completion timestamps.
    if (isDirect && !g_inPresent) {
        if (!self.renderSubmitStartedThisFrame_.exchange(true, std::memory_order_acq_rel)) {
            StreamlineBridge::Instance().MarkSimulationEnd();
            StreamlineBridge::Instance().MarkRenderSubmitStart();
        }
        if (numCommandLists > 0 && ppCommandLists) {
            self.lastDirectCmdList_ = ppCommandLists[numCommandLists - 1];
        }
    }

    self.origExecuteCommandLists_(selfQueue, numCommandLists, ppCommandLists);
}

void DX12Hook::PrePresentCommon(IDXGISwapChain* swapChain) {
    // Late-attach NGX hooks once RDR2 loads _nvngx.dll
    NGXInterceptor::Instance().TryAttachToLoadedNGX();

    const bool focused = IsGameWindowFocused();
    gameFocused_.store(focused, std::memory_order_relaxed);
    const bool regainedFocus = focused && !wasGameFocused_;
    if (regainedFocus) {
        LOG_INFO("Game window regained focus - resuming DLSS-FG and Reflex.");
    } else if (!focused && wasGameFocused_) {
        LOG_INFO("Game window unfocused (Alt-Tab) - pausing DLSS-FG and Reflex.");
    }
    wasGameFocused_ = focused;

    // Poll hotkeys only while the game window has focus
    if (focused) {
        HotkeyManager::Instance().Poll();
    }

    // Streamline sl.dlss_g requires IDXGISwapChain3::GetCurrentBackBufferIndex() to be called
    // once per frame on its proxy swapchain to keep frame tracking synchronized (fixes
    // eDLSSGStatusFailGetCurrentBackBufferIndexNotCalled in RDR2).
    if (swapChain) {
        Microsoft::WRL::ComPtr<IDXGISwapChain3> sc3;
        if (SUCCEEDED(swapChain->QueryInterface(IID_PPV_ARGS(&sc3))) && sc3) {
            (void)sc3->GetCurrentBackBufferIndex();
        }
    }

    // Refresh swapchain dimensions if needed
    if (backbufferWidth_ == 0 || backbufferHeight_ == 0) {
        DXGI_SWAP_CHAIN_DESC desc{};
        if (swapChain && SUCCEEDED(swapChain->GetDesc(&desc))) {
            backbufferWidth_ = desc.BufferDesc.Width;
            backbufferHeight_ = desc.BufferDesc.Height;
            backbufferCount_ = desc.BufferCount;
            backbufferFormat_ = desc.BufferDesc.Format;
        }
    }

    auto& sl = StreamlineBridge::Instance();
    // Ensure a valid frame token exists on frame 0; subsequent tokens advance in PostPresentCommon()
    // so SimulationStart, RenderSubmit, Constants, Tags, and Present all share the exact same FrameToken.
    sl.EnsureFrameToken(frameCounter_.load());

    FrameResources res{};
    if (focused) {
        res = NGXInterceptor::Instance().ConsumeLatestFrameResources();
        if (regainedFocus) {
            res.reset = true;
        }
    }

    sl::Constants constants{};
    if (focused) {
        CameraBridge::Instance().BuildFrameConstants(
            res,
            backbufferWidth_,
            backbufferHeight_,
            constants);
    }

    sl.PreparePresent(
        lastDirectCmdList_,
        res,
        constants,
        backbufferWidth_,
        backbufferHeight_,
        backbufferFormat_,
        backbufferCount_,
        focused);

    if (renderSubmitStartedThisFrame_.load(std::memory_order_acquire)) {
        sl.MarkRenderSubmitEnd();
    }
    sl.MarkPresentStart();
}

void DX12Hook::PostPresentCommon() {
    auto& sl = StreamlineBridge::Instance();
    sl.MarkPresentEnd();

    if (qpcFreq_ == 0) {
        LARGE_INTEGER freq{};
        QueryPerformanceFrequency(&freq);
        qpcFreq_ = freq.QuadPart;
    }
    LARGE_INTEGER nowQpc{};
    QueryPerformanceCounter(&nowQpc);

    const bool focused = gameFocused_.load(std::memory_order_relaxed);
    if (!focused) {
        // Gently cap background rendering framerate while Alt-Tabbed so Borderless Windowed
        // rendering does not saturate the GPU and lag Windows desktop input.
        const uint32_t bgCap = ConfigManager::Instance().GetSnapshot().backgroundFpsCap;
        if (bgCap > 0 && qpcFreq_ > 0) {
            const double targetSec = 1.0 / static_cast<double>(bgCap);
            const double sinceLastSec = (lastPresentQpc_ > 0)
                                            ? static_cast<double>(nowQpc.QuadPart - lastPresentQpc_) / static_cast<double>(qpcFreq_)
                                            : 0.0;
            const double remainMs = (targetSec - sinceLastSec) * 1000.0;
            if (remainMs >= 1.0) {
                Sleep(static_cast<DWORD>(std::min(remainMs, 50.0)));
                QueryPerformanceCounter(&nowQpc);
            }
        }
        lastPresentQpc_ = nowQpc.QuadPart;
        fpsWindowStartQpc_ = nowQpc.QuadPart;
        fpsWindowFrames_ = 0;
        fpsWindowPresentedSum_ = 0.0;

        const uint32_t nextFrameIdx = frameCounter_.fetch_add(1) + 1;
        sl.BeginNextFrame(nextFrameIdx, false);
        renderSubmitStartedThisFrame_.store(false, std::memory_order_release);
        return;
    }

    lastPresentQpc_ = nowQpc.QuadPart;

    // Update smoothed native & post-FG FPS + average PC latency (~350ms sampling window)
    if (fpsWindowStartQpc_ == 0) {
        fpsWindowStartQpc_ = nowQpc.QuadPart;
    }
    ++fpsWindowFrames_;
    const auto slStatus = sl.GetStatus();
    const uint32_t mult = slStatus.dlssgCurrentlyActive ? std::max<uint32_t>(1u, slStatus.framesPresentedPerNative) : 1u;
    fpsWindowPresentedSum_ += static_cast<double>(mult);

    const double elapsedSec = static_cast<double>(nowQpc.QuadPart - fpsWindowStartQpc_) /
                              static_cast<double>(qpcFreq_ > 0 ? qpcFreq_ : 1);
    if (elapsedSec >= 0.35 && fpsWindowFrames_ > 0) {
        const float nativeFps = static_cast<float>(static_cast<double>(fpsWindowFrames_) / elapsedSec);
        const float fgFps = static_cast<float>(fpsWindowPresentedSum_ / elapsedSec);
        const float avgPcLatencyMs = sl.QueryAveragePcLatencyMs();
        OsdOverlay::Instance().UpdateMetrics(nativeFps, fgFps, avgPcLatencyMs);
        fpsWindowStartQpc_ = nowQpc.QuadPart;
        fpsWindowFrames_ = 0;
        fpsWindowPresentedSum_ = 0.0;
    }

    // Advance to the next frame token, run Reflex Sleep at start of frame N+1, then mark SimulationStart
    const uint32_t nextFrameIdx = frameCounter_.fetch_add(1) + 1;
    sl.BeginNextFrame(nextFrameIdx, true);
    renderSubmitStartedThisFrame_.store(false, std::memory_order_release);
    sl.MarkSimulationStart();
}

HRESULT STDMETHODCALLTYPE DX12Hook::Hooked_Present(IDXGISwapChain* selfSwap, UINT syncInterval, UINT flags) {
    auto& self = Instance();
    if (g_inPresent) {
        return self.origPresent_(selfSwap, syncInterval, flags);
    }
    g_inPresent = true;
    self.PrePresentCommon(selfSwap);
    const HRESULT hr = self.origPresent_(selfSwap, syncInterval, flags);
    self.PostPresentCommon();
    g_inPresent = false;
    return hr;
}

HRESULT STDMETHODCALLTYPE DX12Hook::Hooked_Present1(
    IDXGISwapChain1* selfSwap,
    UINT syncInterval,
    UINT flags,
    const DXGI_PRESENT_PARAMETERS* presentParameters) {
    auto& self = Instance();
    if (g_inPresent) {
        return self.origPresent1_(selfSwap, syncInterval, flags, presentParameters);
    }
    g_inPresent = true;
    self.PrePresentCommon(selfSwap);
    const HRESULT hr = self.origPresent1_(selfSwap, syncInterval, flags, presentParameters);
    self.PostPresentCommon();
    g_inPresent = false;
    return hr;
}

HRESULT STDMETHODCALLTYPE DX12Hook::Hooked_ResizeBuffers(
    IDXGISwapChain* selfSwap,
    UINT bufferCount,
    UINT width,
    UINT height,
    DXGI_FORMAT newFormat,
    UINT swapChainFlags) {
    auto& self = Instance();
    LOG_INFO("SwapChain::ResizeBuffers(%ux%u, buffers=%u, fmt=%d) - releasing capture pool.",
             width, height, bufferCount, static_cast<int>(newFormat));

    NGXInterceptor::Instance().ResetCapturePool();

    const HRESULT hr = self.origResizeBuffers_(selfSwap, bufferCount, width, height, newFormat, swapChainFlags);
    if (SUCCEEDED(hr)) {
        std::lock_guard<std::mutex> lock(self.mutex_);
        if (width > 0) self.backbufferWidth_ = width;
        if (height > 0) self.backbufferHeight_ = height;
        if (bufferCount > 0) self.backbufferCount_ = bufferCount;
        if (newFormat != DXGI_FORMAT_UNKNOWN) self.backbufferFormat_ = newFormat;
    }
    return hr;
}

} // namespace rdr2mod
