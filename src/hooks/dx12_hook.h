#pragma once

#include <Windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <atomic>
#include <cstdint>
#include <mutex>

namespace rdr2mod {

class DX12Hook {
public:
    static DX12Hook& Instance();

    bool Install();
    void Shutdown();

    // Called from DXGI proxy exports or ASI hooks when a DXGI factory is created
    void OnFactoryCreated(REFIID riid, void** ppFactory);

    HWND GetGameWindow() const { return gameHwnd_.load(); }
    ID3D12Device* GetDevice() const { return device_; }
    bool IsGameWindowFocused() const;
    bool IsGameFocusedCached() const { return gameFocused_.load(std::memory_order_relaxed); }

private:
    DX12Hook() = default;

    void HookFactoryVtable(IDXGIFactory2* factory);
    void HookSwapChainVtable(IDXGISwapChain* swapChain);
    void HookCommandQueueVtable(ID3D12CommandQueue* queue);
    void OnSwapChainCreated(IUnknown* pDevice, HWND hWnd, uint32_t width, uint32_t height, uint32_t bufferCount, DXGI_FORMAT format, IDXGISwapChain** ppSwapChain);

    // Detour targets
    using PFN_CreateDXGIFactory1 = HRESULT(WINAPI*)(REFIID, void**);
    using PFN_CreateDXGIFactory2 = HRESULT(WINAPI*)(UINT, REFIID, void**);
    using PFN_D3D12CreateDevice = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
    using PFN_CreateSwapChain = HRESULT(STDMETHODCALLTYPE*)(
        IDXGIFactory*,
        IUnknown*,
        DXGI_SWAP_CHAIN_DESC*,
        IDXGISwapChain**);
    using PFN_CreateSwapChainForHwnd = HRESULT(STDMETHODCALLTYPE*)(
        IDXGIFactory2*,
        IUnknown*,
        HWND,
        const DXGI_SWAP_CHAIN_DESC1*,
        const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*,
        IDXGIOutput*,
        IDXGISwapChain1**);
    using PFN_Present = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
    using PFN_Present1 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
    using PFN_ResizeBuffers = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
    using PFN_ExecuteCommandLists = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);

    static HRESULT WINAPI Hooked_CreateDXGIFactory1(REFIID riid, void** ppFactory);
    static HRESULT WINAPI Hooked_CreateDXGIFactory2(UINT Flags, REFIID riid, void** ppFactory);
    static HRESULT WINAPI Hooked_D3D12CreateDevice(
        IUnknown* pAdapter,
        D3D_FEATURE_LEVEL MinimumFeatureLevel,
        REFIID riid,
        void** ppDevice);

    static HRESULT STDMETHODCALLTYPE Hooked_CreateSwapChain(
        IDXGIFactory* self,
        IUnknown* pDevice,
        DXGI_SWAP_CHAIN_DESC* pDesc,
        IDXGISwapChain** ppSwapChain);

    static HRESULT STDMETHODCALLTYPE Hooked_CreateSwapChainForHwnd(
        IDXGIFactory2* self,
        IUnknown* pDevice,
        HWND hWnd,
        const DXGI_SWAP_CHAIN_DESC1* pDesc,
        const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc,
        IDXGIOutput* pRestrictToOutput,
        IDXGISwapChain1** ppSwapChain);

    static HRESULT STDMETHODCALLTYPE Hooked_Present(IDXGISwapChain* self, UINT syncInterval, UINT flags);
    static HRESULT STDMETHODCALLTYPE Hooked_Present1(
        IDXGISwapChain1* self,
        UINT syncInterval,
        UINT flags,
        const DXGI_PRESENT_PARAMETERS* presentParameters);
    static HRESULT STDMETHODCALLTYPE Hooked_ResizeBuffers(
        IDXGISwapChain* self,
        UINT bufferCount,
        UINT width,
        UINT height,
        DXGI_FORMAT newFormat,
        UINT swapChainFlags);
    static void STDMETHODCALLTYPE Hooked_ExecuteCommandLists(
        ID3D12CommandQueue* self,
        UINT numCommandLists,
        ID3D12CommandList* const* ppCommandLists);

    void PrePresentCommon(IDXGISwapChain* swapChain);
    void PostPresentCommon();

    std::mutex mutex_;
    std::atomic<bool> installed_{false};
    std::atomic<bool> factoryHooked_{false};
    std::atomic<bool> swapChainHooked_{false};
    std::atomic<bool> queueHooked_{false};
    std::atomic<HWND> gameHwnd_{nullptr};
    std::atomic<uint32_t> frameCounter_{0};
    std::atomic<bool> renderSubmitStartedThisFrame_{false};
    std::atomic<bool> gameFocused_{true};
    bool wasGameFocused_ = true;

    ID3D12Device* device_ = nullptr;
    ID3D12CommandQueue* directQueue_ = nullptr;
    ID3D12CommandList* lastDirectCmdList_ = nullptr;

    uint32_t backbufferWidth_ = 0;
    uint32_t backbufferHeight_ = 0;
    uint32_t backbufferCount_ = 2;
    DXGI_FORMAT backbufferFormat_ = DXGI_FORMAT_R8G8B8A8_UNORM;

    // Native & post-FG FPS sampling window (Present thread)
    int64_t qpcFreq_ = 0;
    int64_t lastPresentQpc_ = 0;
    int64_t fpsWindowStartQpc_ = 0;
    uint32_t fpsWindowFrames_ = 0;
    double fpsWindowPresentedSum_ = 0.0;

    PFN_CreateDXGIFactory1 origCreateDXGIFactory1_ = nullptr;
    PFN_CreateDXGIFactory2 origCreateDXGIFactory2_ = nullptr;
    PFN_D3D12CreateDevice origD3D12CreateDevice_ = nullptr;
    PFN_CreateSwapChain origCreateSwapChain_ = nullptr;
    PFN_CreateSwapChainForHwnd origCreateSwapChainForHwnd_ = nullptr;
    PFN_Present origPresent_ = nullptr;
    PFN_Present1 origPresent1_ = nullptr;
    PFN_ResizeBuffers origResizeBuffers_ = nullptr;
    PFN_ExecuteCommandLists origExecuteCommandLists_ = nullptr;
};

} // namespace rdr2mod
