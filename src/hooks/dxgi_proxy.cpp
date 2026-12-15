#include "hooks/dxgi_proxy.h"
#include "hooks/dx12_hook.h"
#include "core/logger.h"
#include "core/runtime.h"
#include "streamline/streamline_bridge.h"

#include <mutex>
#include <string>

namespace rdr2mod {

namespace {

std::mutex g_dxgiMutex;
HMODULE g_realDxgi = nullptr;

using PFN_CreateDXGIFactory = HRESULT(WINAPI*)(REFIID, void**);
using PFN_CreateDXGIFactory1 = HRESULT(WINAPI*)(REFIID, void**);
using PFN_CreateDXGIFactory2 = HRESULT(WINAPI*)(UINT, REFIID, void**);
using PFN_Generic0 = HRESULT(WINAPI*)();
using PFN_Generic2 = HRESULT(WINAPI*)(UINT, REFIID, void**);
using PFN_GenericPtr = HRESULT(WINAPI*)(void*, void*, void*, void*, void*);

template <typename T>
T GetRealExport(const char* name) {
    if (!g_realDxgi) {
        DXGIProxy::LoadSystemDXGI();
    }
    return g_realDxgi ? reinterpret_cast<T>(GetProcAddress(g_realDxgi, name)) : nullptr;
}

} // namespace

bool DXGIProxy::LoadSystemDXGI() {
    std::lock_guard<std::mutex> lock(g_dxgiMutex);
    if (g_realDxgi) {
        return true;
    }

    wchar_t sysDir[MAX_PATH]{};
    if (GetSystemDirectoryW(sysDir, MAX_PATH) == 0) {
        return false;
    }

    std::wstring realPath = std::wstring(sysDir) + L"\\dxgi.dll";
    g_realDxgi = LoadLibraryW(realPath.c_str());
    if (!g_realDxgi) {
        LOG_ERROR("Failed to load real System32\\dxgi.dll (error=%lu).", GetLastError());
        return false;
    }

    LOG_INFO("Loaded real system DXGI from '%ls'.", realPath.c_str());
    return true;
}

void DXGIProxy::UnloadSystemDXGI() {
    std::lock_guard<std::mutex> lock(g_dxgiMutex);
    if (g_realDxgi) {
        FreeLibrary(g_realDxgi);
        g_realDxgi = nullptr;
    }
}

HMODULE DXGIProxy::GetSystemDXGIModule() {
    if (!g_realDxgi) {
        LoadSystemDXGI();
    }
    return g_realDxgi;
}

} // namespace rdr2mod

#if defined(RDR2_BUILD_AS_DXGI_PROXY) && RDR2_BUILD_AS_DXGI_PROXY

extern "C" {

HRESULT WINAPI Proxy_CreateDXGIFactory(REFIID riid, void** ppFactory) {
    const bool reentrant = rdr2mod::IsModInitializingOnCurrentThread();
    if (!reentrant) {
        rdr2mod::EnsureModRuntimeInitialized();
    }
    auto fn = rdr2mod::GetRealExport<rdr2mod::PFN_CreateDXGIFactory>("CreateDXGIFactory");
    if (!fn) return E_FAIL;

    const HRESULT hr = fn(riid, ppFactory);
    if (!reentrant && SUCCEEDED(hr) && ppFactory && *ppFactory) {
        rdr2mod::DX12Hook::Instance().OnFactoryCreated(riid, ppFactory);
    }
    return hr;
}

HRESULT WINAPI Proxy_CreateDXGIFactory1(REFIID riid, void** ppFactory) {
    const bool reentrant = rdr2mod::IsModInitializingOnCurrentThread();
    if (!reentrant) {
        rdr2mod::EnsureModRuntimeInitialized();
    }
    auto fn = rdr2mod::GetRealExport<rdr2mod::PFN_CreateDXGIFactory1>("CreateDXGIFactory1");
    if (!fn) return E_FAIL;

    const HRESULT hr = fn(riid, ppFactory);
    if (!reentrant && SUCCEEDED(hr) && ppFactory && *ppFactory) {
        rdr2mod::DX12Hook::Instance().OnFactoryCreated(riid, ppFactory);
    }
    return hr;
}

HRESULT WINAPI Proxy_CreateDXGIFactory2(UINT Flags, REFIID riid, void** ppFactory) {
    const bool reentrant = rdr2mod::IsModInitializingOnCurrentThread();
    if (!reentrant) {
        rdr2mod::EnsureModRuntimeInitialized();
    }
    auto fn = rdr2mod::GetRealExport<rdr2mod::PFN_CreateDXGIFactory2>("CreateDXGIFactory2");
    if (!fn) return E_FAIL;

    const HRESULT hr = fn(Flags, riid, ppFactory);
    if (!reentrant && SUCCEEDED(hr) && ppFactory && *ppFactory) {
        rdr2mod::DX12Hook::Instance().OnFactoryCreated(riid, ppFactory);
    }
    return hr;
}

HRESULT WINAPI Proxy_DXGIDeclareAdapterRemovalSupport() {
    auto fn = rdr2mod::GetRealExport<rdr2mod::PFN_Generic0>("DXGIDeclareAdapterRemovalSupport");
    return fn ? fn() : E_NOTIMPL;
}

HRESULT WINAPI Proxy_DXGIGetDebugInterface1(UINT Flags, REFIID riid, void** pDebug) {
    auto fn = rdr2mod::GetRealExport<rdr2mod::PFN_Generic2>("DXGIGetDebugInterface1");
    return fn ? fn(Flags, riid, pDebug) : E_NOTIMPL;
}

HRESULT WINAPI Proxy_DXGID3D10CreateDevice(void* a, void* b, void* c, void* d, void* e) {
    auto fn = rdr2mod::GetRealExport<rdr2mod::PFN_GenericPtr>("DXGID3D10CreateDevice");
    return fn ? fn(a, b, c, d, e) : E_NOTIMPL;
}

HRESULT WINAPI Proxy_DXGID3D10CreateLayeredDevice(void* a, void* b, void* c, void* d, void* e) {
    auto fn = rdr2mod::GetRealExport<rdr2mod::PFN_GenericPtr>("DXGID3D10CreateLayeredDevice");
    return fn ? fn(a, b, c, d, e) : E_NOTIMPL;
}

SIZE_T WINAPI Proxy_DXGID3D10GetLayeredDeviceSize(const void* pLayers, UINT NumLayers) {
    using Fn = SIZE_T(WINAPI*)(const void*, UINT);
    auto fn = rdr2mod::GetRealExport<Fn>("DXGID3D10GetLayeredDeviceSize");
    return fn ? fn(pLayers, NumLayers) : 0;
}

HRESULT WINAPI Proxy_DXGID3D10RegisterLayers(const void* pLayers, UINT NumLayers) {
    using Fn = HRESULT(WINAPI*)(const void*, UINT);
    auto fn = rdr2mod::GetRealExport<Fn>("DXGID3D10RegisterLayers");
    return fn ? fn(pLayers, NumLayers) : E_NOTIMPL;
}

HRESULT WINAPI Proxy_DXGIReportAdapterConfiguration(void* a) {
    using Fn = HRESULT(WINAPI*)(void*);
    auto fn = rdr2mod::GetRealExport<Fn>("DXGIReportAdapterConfiguration");
    return fn ? fn(a) : E_NOTIMPL;
}

HRESULT WINAPI Proxy_ApplyCompatResolutionQuirking(void* a, void* b) {
    using Fn = HRESULT(WINAPI*)(void*, void*);
    auto fn = rdr2mod::GetRealExport<Fn>("ApplyCompatResolutionQuirking");
    return fn ? fn(a, b) : E_NOTIMPL;
}

HRESULT WINAPI Proxy_CompatString(void* a, void* b, void* c, void* d) {
    using Fn = HRESULT(WINAPI*)(void*, void*, void*, void*);
    auto fn = rdr2mod::GetRealExport<Fn>("CompatString");
    return fn ? fn(a, b, c, d) : E_NOTIMPL;
}

HRESULT WINAPI Proxy_CompatValue(void* a, void* b) {
    using Fn = HRESULT(WINAPI*)(void*, void*);
    auto fn = rdr2mod::GetRealExport<Fn>("CompatValue");
    return fn ? fn(a, b) : E_NOTIMPL;
}

HRESULT WINAPI Proxy_DXGIDumpJournal(void* a) {
    using Fn = HRESULT(WINAPI*)(void*);
    auto fn = rdr2mod::GetRealExport<Fn>("DXGIDumpJournal");
    return fn ? fn(a) : E_NOTIMPL;
}

HRESULT WINAPI Proxy_SetAppCompatStringPointer(SIZE_T a, const char* b) {
    using Fn = HRESULT(WINAPI*)(SIZE_T, const char*);
    auto fn = rdr2mod::GetRealExport<Fn>("SetAppCompatStringPointer");
    return fn ? fn(a, b) : E_NOTIMPL;
}

HRESULT WINAPI Proxy_UpdateHMDEmulationStatus(BOOL a) {
    using Fn = HRESULT(WINAPI*)(BOOL);
    auto fn = rdr2mod::GetRealExport<Fn>("UpdateHMDEmulationStatus");
    return fn ? fn(a) : E_NOTIMPL;
}

} // extern "C"

#endif // RDR2_BUILD_AS_DXGI_PROXY
