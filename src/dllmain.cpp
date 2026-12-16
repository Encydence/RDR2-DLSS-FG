#include "core/config.h"
#include "core/logger.h"
#include "core/runtime.h"
#include "hooks/dx12_hook.h"
#include "hooks/dxgi_proxy.h"
#include "hooks/ngx_interceptor.h"
#include "reflex2/camera_bridge.h"
#include "reflex2/raw_input_hook.h"
#include "streamline/streamline_bridge.h"
#include "ui/osd_overlay.h"

#if defined(RDR2_HAS_MINHOOK) && RDR2_HAS_MINHOOK
#include <MinHook.h>
#endif

#include <Windows.h>
#include <filesystem>
#include <mutex>
#include <string>

namespace {

HMODULE g_selfModule = nullptr;
std::once_flag g_initOnce;
thread_local bool g_inModInit = false;

std::wstring GetModuleDirectory(HMODULE mod) {
    wchar_t pathBuf[MAX_PATH]{};
    GetModuleFileNameW(mod, pathBuf, MAX_PATH);
    return std::filesystem::path(pathBuf).parent_path().wstring();
}

void InitializeRuntimeInternal() {
    const std::wstring baseDir = GetModuleDirectory(g_selfModule);
    const std::wstring logPath = (std::filesystem::path(baseDir) / L"RDR2_DLSSG_Reflex2.log").wstring();
    const std::wstring iniPath = (std::filesystem::path(baseDir) / L"RDR2_DLSSG_Reflex2.ini").wstring();

    rdr2mod::Logger::Instance().Init(logPath, rdr2mod::LogLevel::Info);
    LOG_INFO("==========================================================");
    LOG_INFO("RDR2 DLSS Frame Generation + Reflex 2 Mod v1.0.0 starting");
    LOG_INFO("Module directory: %ls", baseDir.c_str());
    LOG_INFO("Build mode: %s", (RDR2_BUILD_AS_DXGI_PROXY ? "dxgi.dll proxy" : "ASI plugin"));
    LOG_INFO("==========================================================");

    rdr2mod::ConfigManager::Instance().Load(iniPath);

#if defined(RDR2_BUILD_AS_DXGI_PROXY) && RDR2_BUILD_AS_DXGI_PROXY
    rdr2mod::DXGIProxy::LoadSystemDXGI();
#endif

#if defined(RDR2_HAS_MINHOOK) && RDR2_HAS_MINHOOK
    if (MH_Initialize() != MH_OK) {
        LOG_ERROR("MH_Initialize() failed!");
    }
#endif

    // Initialize NVIDIA Streamline BEFORE RDR2 creates its DXGI factory & D3D12 device
    rdr2mod::StreamlineBridge::Instance().LoadAndInit(baseDir);

    // Install D3D12 & NGX hooks
    rdr2mod::DX12Hook::Instance().Install();
    rdr2mod::NGXInterceptor::Instance().Install();

    // Optional RAGE camera matrix AOB scanner
    rdr2mod::CameraBridge::Instance().InitScanner();
}

#if !defined(RDR2_BUILD_AS_DXGI_PROXY) || !RDR2_BUILD_AS_DXGI_PROXY
DWORD WINAPI AsiBootstrapThread(LPVOID) {
    rdr2mod::EnsureModRuntimeInitialized();
    return 0;
}
#endif

void ShutdownMod() {
    LOG_INFO("RDR2 DLSS-G + Reflex 2 Mod shutting down...");
    rdr2mod::OsdOverlay::Instance().Shutdown();
    rdr2mod::RawInputHook::Instance().Detach();
    rdr2mod::NGXInterceptor::Instance().Shutdown();
    rdr2mod::DX12Hook::Instance().Shutdown();
    rdr2mod::StreamlineBridge::Instance().Shutdown();

#if defined(RDR2_HAS_MINHOOK) && RDR2_HAS_MINHOOK
    MH_DisableHook(MH_ALL_HOOKS);
    MH_Uninitialize();
#endif

#if defined(RDR2_BUILD_AS_DXGI_PROXY) && RDR2_BUILD_AS_DXGI_PROXY
    rdr2mod::DXGIProxy::UnloadSystemDXGI();
#endif

    rdr2mod::Logger::Instance().Shutdown();
}

} // namespace

namespace rdr2mod {

bool IsModInitializingOnCurrentThread() {
    return g_inModInit;
}

void EnsureModRuntimeInitialized() {
    if (g_inModInit) {
        return;
    }
    struct Guard {
        Guard() { g_inModInit = true; }
        ~Guard() { g_inModInit = false; }
    } guard;
    std::call_once(g_initOnce, InitializeRuntimeInternal);
}

} // namespace rdr2mod

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved) {
    switch (reason) {
        case DLL_PROCESS_ATTACH:
            DisableThreadLibraryCalls(hModule);
            g_selfModule = hModule;
            // Never call LoadLibrary inside DllMain (avoids Windows Loader Lock deadlock).
            // - In dxgi.dll proxy mode, EnsureModRuntimeInitialized() runs synchronously on the
            //   very first CreateDXGIFactory* call before RDR2 initializes DX12.
            // - In ASI mode, bootstrap on a dedicated thread outside loader lock.
#if !defined(RDR2_BUILD_AS_DXGI_PROXY) || !RDR2_BUILD_AS_DXGI_PROXY
            if (HANDLE th = CreateThread(nullptr, 0, AsiBootstrapThread, nullptr, 0, nullptr)) {
                CloseHandle(th);
            }
#endif
            break;

        case DLL_PROCESS_DETACH:
            // Avoid risky teardown if the process is being forcefully terminated
            if (lpReserved == nullptr) {
                ShutdownMod();
            }
            break;

        default:
            break;
    }
    return TRUE;
}
