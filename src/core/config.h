#pragma once

#include <cstdint>
#include <mutex>
#include <string>

namespace rdr2mod {

enum class DLSSGModeSetting : uint32_t {
    Off     = 0,
    On      = 1,
    Auto    = 2,
    Dynamic = 3,
};

enum class ReflexModeSetting : uint32_t {
    Off                 = 0,
    LowLatency          = 1,
    LowLatencyWithBoost = 2,
};

struct ModConfig {
    // General
    std::wstring streamlineDir = L"streamline";
    uint32_t logLevel = 1; // 0=Debug, 1=Info, 2=Warn, 3=Error
    bool enableHotkeys = true;
    bool osdPinned = false;
    uint32_t backgroundFpsCap = 30; // Cap background framerate when Alt-Tabbed (0 = uncapped)

    // DLSS Frame Generation (DLSS-G / Multi-Frame Generation)
    DLSSGModeSetting dlssgMode = DLSSGModeSetting::On;
    uint32_t numFramesToGenerate = 1; // 1 = 2x, 2 = 3x, 3 = 4x, ..., up to GPU max
    float dynamicTargetFps = 0.0f;    // 0 = monitor refresh rate (when mode == Dynamic)
    bool enableHudlessCapture = false; // RDR2 DLSS Output is pre-tonemap FP16; disabled by default
    bool enableUiRecomposition = false;
    bool disableDuringLoadingOrMenus = true;

    // NVIDIA Reflex
    ReflexModeSetting reflexMode = ReflexModeSetting::LowLatencyWithBoost;
    uint32_t reflexFpsCap = 0;        // 0 = uncapped

    // Fallback camera projection parameters
    float verticalFovDegrees = 55.0f;
    float nearPlane = 0.1f;
    float farPlane = 10000.0f;
    bool depthInverted = true;        // RDR2 uses reversed-Z depth buffer

    // Hotkeys (Win32 VK_* codes)
    uint32_t vkToggleOsd = 0x77;       // VK_F8
    uint32_t vkToggleDlssg = 0x78;     // VK_F9
    uint32_t vkCycleMfg = 0x79;        // VK_F10
    uint32_t vkCycleReflexMode = 0x7A; // VK_F11
    uint32_t vkReloadConfig = 0x7B;    // VK_F12
};

class ConfigManager {
public:
    static ConfigManager& Instance();

    bool Load(const std::wstring& iniPath);
    bool Reload();
    bool Save() const;

    ModConfig GetSnapshot() const;
    void Update(const ModConfig& updated, bool persistToDisk = false);

    const std::wstring& GetIniPath() const { return iniPath_; }

private:
    ConfigManager() = default;

    bool SaveUnlocked() const;

    mutable std::mutex mutex_;
    std::wstring iniPath_;
    ModConfig config_{};
};

const char* ToString(DLSSGModeSetting mode);
const char* ToString(ReflexModeSetting mode);

} // namespace rdr2mod
