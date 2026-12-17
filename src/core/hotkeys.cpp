#include "core/hotkeys.h"
#include "core/config.h"
#include "core/logger.h"
#include "streamline/streamline_bridge.h"
#include "ui/osd_overlay.h"

#include <Windows.h>
#include <cstdio>

namespace rdr2mod {

HotkeyManager& HotkeyManager::Instance() {
    static HotkeyManager instance;
    return instance;
}

bool HotkeyManager::WasJustPressed(uint32_t vk, bool& prevState) {
    if (vk == 0) return false;
    const bool down = (GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) != 0;
    const bool triggered = down && !prevState;
    prevState = down;
    return triggered;
}

void HotkeyManager::Poll() {
    ModConfig cfg = ConfigManager::Instance().GetSnapshot();
    if (!cfg.enableHotkeys) {
        return;
    }

    if (WasJustPressed(cfg.vkToggleOsd, prevToggleOsd_)) {
        OsdOverlay::Instance().TogglePinned();
        cfg.osdPinned = OsdOverlay::Instance().IsPinned();
        ConfigManager::Instance().Update(cfg, true);
        LOG_INFO("[Hotkey] OSD pinned -> %s (saved)", cfg.osdPinned ? "ON" : "OFF");
    }

    if (WasJustPressed(cfg.vkToggleDlssg, prevToggleDlssg_)) {
        cfg.dlssgMode = (cfg.dlssgMode == DLSSGModeSetting::Off)
                            ? DLSSGModeSetting::On
                            : DLSSGModeSetting::Off;
        // Reflex cannot be Off while Frame Generation is enabled; promote Off -> On automatically
        if (cfg.dlssgMode != DLSSGModeSetting::Off && cfg.reflexMode == ReflexModeSetting::Off) {
            cfg.reflexMode = ReflexModeSetting::LowLatency;
        }
        ConfigManager::Instance().Update(cfg, true);
        LOG_INFO("[Hotkey] DLSS Frame Generation -> %s (saved)", ToString(cfg.dlssgMode));

        char msg[96]{};
        if (cfg.dlssgMode == DLSSGModeSetting::Off) {
            std::snprintf(msg, sizeof(msg), "Frame Gen: OFF");
        } else {
            const uint32_t mult = cfg.numFramesToGenerate + 1u;
            if (mult <= 2u) {
                std::snprintf(msg, sizeof(msg), "Frame Gen: ON (%ux)", mult);
            } else {
                std::snprintf(msg, sizeof(msg), "Multi-Frame Gen: ON (%ux)", mult);
            }
        }
        OsdOverlay::Instance().ShowNotification(msg);
    }

    if (WasJustPressed(cfg.vkCycleMfg, prevCycleMfg_)) {
        const auto status = StreamlineBridge::Instance().GetStatus();
        const uint32_t maxGen = status.maxGeneratedFrames > 0 ? status.maxGeneratedFrames : 1u;
        cfg.numFramesToGenerate = (cfg.numFramesToGenerate % maxGen) + 1u;
        ConfigManager::Instance().Update(cfg, true);
        const uint32_t mult = cfg.numFramesToGenerate + 1u;
        LOG_INFO("[Hotkey] DLSS-G Multiplier -> %ux (numFramesToGenerate=%u, max=%u, saved)",
                 mult, cfg.numFramesToGenerate, maxGen);

        char msg[96]{};
        if (mult <= 2u) {
            std::snprintf(msg, sizeof(msg), "Frame Gen: %ux", mult);
        } else {
            std::snprintf(msg, sizeof(msg), "Multi-Frame Gen: %ux", mult);
        }
        OsdOverlay::Instance().ShowNotification(msg);
    }

    if (WasJustPressed(cfg.vkCycleReflexMode, prevCycleReflex_)) {
        const bool fgEnabled = (cfg.dlssgMode != DLSSGModeSetting::Off);
        if (fgEnabled) {
            // While Frame Generation is enabled, cycle strictly between ON and ON + Boost
            cfg.reflexMode = (cfg.reflexMode == ReflexModeSetting::LowLatency)
                                 ? ReflexModeSetting::LowLatencyWithBoost
                                 : ReflexModeSetting::LowLatency;
        } else {
            // While Frame Generation is OFF, cycle OFF -> ON -> ON + Boost
            const uint32_t next = (static_cast<uint32_t>(cfg.reflexMode) + 1u) % 3u;
            cfg.reflexMode = static_cast<ReflexModeSetting>(next);
        }
        ConfigManager::Instance().Update(cfg, true);
        LOG_INFO("[Hotkey] Reflex Mode -> %s (saved)", ToString(cfg.reflexMode));

        const char* toast = "Reflex: OFF";
        if (cfg.reflexMode == ReflexModeSetting::LowLatency) {
            toast = "Reflex: ON";
        } else if (cfg.reflexMode == ReflexModeSetting::LowLatencyWithBoost) {
            toast = "Reflex: ON + Boost";
        }
        OsdOverlay::Instance().ShowNotification(toast);
    }

    if (WasJustPressed(cfg.vkReloadConfig, prevReload_)) {
        ConfigManager::Instance().Reload();
        const ModConfig reloaded = ConfigManager::Instance().GetSnapshot();
        OsdOverlay::Instance().SetPinned(reloaded.osdPinned);
        LOG_INFO("[Hotkey] Reloaded RDR2_DLSS_FG.ini");
        OsdOverlay::Instance().ShowNotification("Config reloaded");
    }
}

} // namespace rdr2mod
