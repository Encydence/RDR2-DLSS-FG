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
    Reflex2FrameWarp    = 3,
};

enum class CoexistencePolicy : uint32_t {
    PreferFrameGen = 0, // When DLSS-G is ON, use Reflex 1+Boost if runtime marks Latewarp mutually exclusive
    PreferReflex2  = 1, // Prioritize Reflex 2 Frame Warp and suspend DLSS-G when incompatible
    ForceBoth      = 2, // Attempt to keep both DLSS-G and Latewarp active simultaneously
};

enum class MvScalePreset : uint32_t {
    PixelPosPos = 0, // (+MV.Scale / renderW, +MV.Scale / renderH)
    PixelNegNeg = 1, // (-MV.Scale / renderW, -MV.Scale / renderH)
    PixelPosNeg = 2, // (+MV.Scale / renderW, -MV.Scale / renderH)
    PixelNegPos = 3, // (-MV.Scale / renderW, +MV.Scale / renderH)
    UvPosPos    = 4, // (+1.0, +1.0) - raw normalized UV
    UvNegNeg    = 5, // (-1.0, -1.0) - inverted normalized UV
};

struct ModConfig {
    // General
    std::wstring streamlineDir = L"streamline";
    uint32_t logLevel = 1; // 0=Debug, 1=Info, 2=Warn, 3=Error
    bool enableHotkeys = true;

    // DLSS Frame Generation (DLSS-G / Multi-Frame Generation)
    DLSSGModeSetting dlssgMode = DLSSGModeSetting::On;
    uint32_t numFramesToGenerate = 1; // 1 = 2x, 2 = 3x (RTX 50), 3 = 4x (RTX 50)
    float dynamicTargetFps = 0.0f;    // 0 = monitor refresh rate (when mode == Dynamic)
    bool enableHudlessCapture = true; // Capture DLSS output before HUD pass to prevent HUD ghosting
    bool enableUiRecomposition = false;
    bool disableDuringLoadingOrMenus = true;
    float mvScaleMultiplierX = 1.0f;  // Fine-tuning multiplier (use -1.0 to invert X MV axis if needed)
    float mvScaleMultiplierY = 1.0f;  // Fine-tuning multiplier (use -1.0 to invert Y MV axis if needed)
    MvScalePreset mvScalePreset = MvScalePreset::PixelPosPos;

    // NVIDIA Reflex & Reflex 2 (Frame Warp / Latewarp)
    ReflexModeSetting reflexMode = ReflexModeSetting::Reflex2FrameWarp;
    CoexistencePolicy coexistencePolicy = CoexistencePolicy::PreferFrameGen;
    uint32_t reflexFpsCap = 0;         // 0 = uncapped
    bool useRawInputPrediction = true; // Sample WM_INPUT mouse deltas right before present
    float mouseSensitivityRadPerCount = 0.0018f;
    float verticalFovDegrees = 55.0f;
    float nearPlane = 0.1f;
    float farPlane = 10000.0f;
    bool depthInverted = true;         // RDR2 uses reversed-Z depth buffer

    // Optional RAGE Engine Camera Matrix Signature (for exact camera pose readback)
    bool enableCameraMemoryScan = false;
    std::string cameraViewProjAob;     // Hex AOB pattern with '?' wildcards
    int32_t cameraRipOffset = 3;
    int32_t cameraRipInstructionLen = 7;

    // Hotkeys (Win32 VK_* codes)
    uint32_t vkCycleMvPreset = 0x76;     // VK_F7
    uint32_t vkToggleOsd = 0x77;         // VK_F8
    uint32_t vkToggleDlssg = 0x78;       // VK_F9
    uint32_t vkCycleMfg = 0x79;          // VK_F10
    uint32_t vkCycleReflexMode = 0x7A;   // VK_F11
    uint32_t vkReloadConfig = 0x7B;      // VK_F12
};

class ConfigManager {
public:
    static ConfigManager& Instance();

    bool Load(const std::wstring& iniPath);
    bool Reload();

    ModConfig GetSnapshot() const;
    void Update(const ModConfig& updated);

    const std::wstring& GetIniPath() const { return iniPath_; }

private:
    ConfigManager() = default;

    mutable std::mutex mutex_;
    std::wstring iniPath_;
    ModConfig config_{};
};

const char* ToString(DLSSGModeSetting mode);
const char* ToString(ReflexModeSetting mode);
const char* ToString(CoexistencePolicy policy);
const char* ToString(MvScalePreset preset);

} // namespace rdr2mod
