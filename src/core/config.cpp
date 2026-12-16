#include "core/config.h"
#include "core/logger.h"

#include <Windows.h>
#include <algorithm>
#include <cstdlib>
#include <iterator>

namespace rdr2mod {

namespace {

int ReadInt(const wchar_t* section, const wchar_t* key, int defaultVal, const std::wstring& path) {
    return static_cast<int>(GetPrivateProfileIntW(section, key, defaultVal, path.c_str()));
}

bool ReadBool(const wchar_t* section, const wchar_t* key, bool defaultVal, const std::wstring& path) {
    return ReadInt(section, key, defaultVal ? 1 : 0, path) != 0;
}

float ReadFloat(const wchar_t* section, const wchar_t* key, float defaultVal, const std::wstring& path) {
    wchar_t buf[128]{};
    GetPrivateProfileStringW(section, key, L"", buf, static_cast<DWORD>(std::size(buf)), path.c_str());
    if (buf[0] == L'\0') {
        return defaultVal;
    }
    wchar_t* endPtr = nullptr;
    const float parsed = std::wcstof(buf, &endPtr);
    return (endPtr && endPtr != buf) ? parsed : defaultVal;
}

std::wstring ReadWString(const wchar_t* section, const wchar_t* key, const wchar_t* defaultVal, const std::wstring& path) {
    wchar_t buf[512]{};
    GetPrivateProfileStringW(section, key, defaultVal, buf, static_cast<DWORD>(std::size(buf)), path.c_str());
    return std::wstring(buf);
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), size, nullptr, nullptr);
    return out;
}

} // namespace

ConfigManager& ConfigManager::Instance() {
    static ConfigManager instance;
    return instance;
}

bool ConfigManager::Load(const std::wstring& iniPath) {
    std::lock_guard<std::mutex> lock(mutex_);
    iniPath_ = iniPath;

    const DWORD attrs = GetFileAttributesW(iniPath_.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        LOG_WARN("Config file not found; using built-in defaults.");
        return false;
    }

    ModConfig cfg{};
    cfg.streamlineDir = ReadWString(L"General", L"StreamlineDir", L"streamline", iniPath_);
    cfg.logLevel = static_cast<uint32_t>(std::clamp(ReadInt(L"General", L"LogLevel", 1, iniPath_), 0, 3));
    cfg.enableHotkeys = ReadBool(L"General", L"EnableHotkeys", true, iniPath_);

    cfg.dlssgMode = static_cast<DLSSGModeSetting>(
        std::clamp(ReadInt(L"DLSS_FrameGeneration", L"Mode", 1, iniPath_), 0, 3));
    cfg.numFramesToGenerate = static_cast<uint32_t>(
        std::clamp(ReadInt(L"DLSS_FrameGeneration", L"NumFramesToGenerate", 1, iniPath_), 1, 3));
    cfg.dynamicTargetFps = std::max(0.0f, ReadFloat(L"DLSS_FrameGeneration", L"DynamicTargetFPS", 0.0f, iniPath_));
    cfg.enableHudlessCapture = ReadBool(L"DLSS_FrameGeneration", L"EnableHUDLessCapture", true, iniPath_);
    cfg.enableUiRecomposition = ReadBool(L"DLSS_FrameGeneration", L"EnableUIRecomposition", false, iniPath_);
    cfg.disableDuringLoadingOrMenus = ReadBool(L"DLSS_FrameGeneration", L"DisableDuringMenus", true, iniPath_);
    cfg.mvScaleMultiplierX = ReadFloat(L"DLSS_FrameGeneration", L"MVScaleMultiplierX", 1.0f, iniPath_);
    cfg.mvScaleMultiplierY = ReadFloat(L"DLSS_FrameGeneration", L"MVScaleMultiplierY", 1.0f, iniPath_);
    cfg.mvScalePreset = static_cast<MvScalePreset>(
        std::clamp(ReadInt(L"DLSS_FrameGeneration", L"MVScalePreset", 0, iniPath_), 0, 5));

    cfg.reflexMode = static_cast<ReflexModeSetting>(
        std::clamp(ReadInt(L"Reflex2", L"Mode", 3, iniPath_), 0, 3));
    cfg.coexistencePolicy = static_cast<CoexistencePolicy>(
        std::clamp(ReadInt(L"Reflex2", L"CoexistencePolicy", 0, iniPath_), 0, 2));
    cfg.reflexFpsCap = static_cast<uint32_t>(std::max(0, ReadInt(L"Reflex2", L"FrameRateLimit", 0, iniPath_)));
    cfg.useRawInputPrediction = ReadBool(L"Reflex2", L"UseRawInputPrediction", true, iniPath_);
    cfg.mouseSensitivityRadPerCount = ReadFloat(L"Reflex2", L"MouseSensitivityRadPerCount", 0.0018f, iniPath_);
    cfg.verticalFovDegrees = std::clamp(ReadFloat(L"Reflex2", L"VerticalFOVDegrees", 55.0f, iniPath_), 20.0f, 130.0f);
    cfg.nearPlane = std::max(0.001f, ReadFloat(L"Reflex2", L"NearPlane", 0.1f, iniPath_));
    cfg.farPlane = std::max(cfg.nearPlane + 1.0f, ReadFloat(L"Reflex2", L"FarPlane", 10000.0f, iniPath_));
    cfg.depthInverted = ReadBool(L"Reflex2", L"DepthInverted", true, iniPath_);

    cfg.enableCameraMemoryScan = ReadBool(L"CameraScanner", L"Enable", false, iniPath_);
    cfg.cameraViewProjAob = WideToUtf8(ReadWString(L"CameraScanner", L"ViewProjAOB", L"", iniPath_));
    cfg.cameraRipOffset = ReadInt(L"CameraScanner", L"RipOffset", 3, iniPath_);
    cfg.cameraRipInstructionLen = ReadInt(L"CameraScanner", L"RipInstructionLength", 7, iniPath_);

    cfg.vkCycleMvPreset = static_cast<uint32_t>(ReadInt(L"Hotkeys", L"CycleMVPreset", VK_F7, iniPath_));
    cfg.vkToggleOsd = static_cast<uint32_t>(ReadInt(L"Hotkeys", L"ToggleOSD", VK_F8, iniPath_));
    cfg.vkToggleDlssg = static_cast<uint32_t>(ReadInt(L"Hotkeys", L"ToggleDLSSG", VK_F9, iniPath_));
    cfg.vkCycleMfg = static_cast<uint32_t>(ReadInt(L"Hotkeys", L"CycleMFG", VK_F10, iniPath_));
    cfg.vkCycleReflexMode = static_cast<uint32_t>(ReadInt(L"Hotkeys", L"CycleReflexMode", VK_F11, iniPath_));
    cfg.vkReloadConfig = static_cast<uint32_t>(ReadInt(L"Hotkeys", L"ReloadConfig", VK_F12, iniPath_));

    config_ = cfg;
    Logger::Instance().SetMinLevel(static_cast<LogLevel>(cfg.logLevel));

    LOG_INFO(
        "Config loaded: DLSS-G=%s (genFrames=%u, hudless=%d), Reflex=%s (policy=%s, fpsCap=%u)",
        ToString(cfg.dlssgMode),
        cfg.numFramesToGenerate,
        cfg.enableHudlessCapture ? 1 : 0,
        ToString(cfg.reflexMode),
        ToString(cfg.coexistencePolicy),
        cfg.reflexFpsCap);

    return true;
}

bool ConfigManager::Reload() {
    std::wstring pathCopy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pathCopy = iniPath_;
    }
    if (pathCopy.empty()) {
        return false;
    }
    return Load(pathCopy);
}

ModConfig ConfigManager::GetSnapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return config_;
}

void ConfigManager::Update(const ModConfig& updated) {
    std::lock_guard<std::mutex> lock(mutex_);
    config_ = updated;
}

const char* ToString(DLSSGModeSetting mode) {
    switch (mode) {
        case DLSSGModeSetting::Off:     return "Off";
        case DLSSGModeSetting::On:      return "On";
        case DLSSGModeSetting::Auto:    return "Auto";
        case DLSSGModeSetting::Dynamic: return "Dynamic";
    }
    return "Unknown";
}

const char* ToString(ReflexModeSetting mode) {
    switch (mode) {
        case ReflexModeSetting::Off:                 return "Off";
        case ReflexModeSetting::LowLatency:          return "Reflex 1 (Low Latency)";
        case ReflexModeSetting::LowLatencyWithBoost: return "Reflex 1 (Low Latency + Boost)";
        case ReflexModeSetting::Reflex2FrameWarp:    return "Reflex 2 (Frame Warp / Latewarp)";
    }
    return "Unknown";
}

const char* ToString(CoexistencePolicy policy) {
    switch (policy) {
        case CoexistencePolicy::PreferFrameGen: return "PreferFrameGen";
        case CoexistencePolicy::PreferReflex2:  return "PreferReflex2";
        case CoexistencePolicy::ForceBoth:      return "ForceBoth";
    }
    return "Unknown";
}

const char* ToString(MvScalePreset preset) {
    switch (preset) {
        case MvScalePreset::PixelPosPos: return "Pixel (+, +)";
        case MvScalePreset::PixelNegNeg: return "Pixel (-, -)";
        case MvScalePreset::PixelPosNeg: return "Pixel (+, -)";
        case MvScalePreset::PixelNegPos: return "Pixel (-, +)";
        case MvScalePreset::UvPosPos:    return "UV (+, +)";
        case MvScalePreset::UvNegNeg:    return "UV (-, -)";
    }
    return "Unknown";
}

} // namespace rdr2mod
