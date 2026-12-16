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

    if (WasJustPressed(cfg.vkCycleMvPreset, prevCycleMvPreset_)) {
        const uint32_t next = (static_cast<uint32_t>(cfg.mvScalePreset) + 1u) % 6u;
        cfg.mvScalePreset = static_cast<MvScalePreset>(next);
        ConfigManager::Instance().Update(cfg);
        LOG_INFO("[Hotkey] MV Scale Preset -> %s", ToString(cfg.mvScalePreset));

        char msg[96]{};
        std::snprintf(msg, sizeof(msg), "Wektory ruchu: %s", ToString(cfg.mvScalePreset));
        OsdOverlay::Instance().ShowNotification(msg);
    }

    if (WasJustPressed(cfg.vkToggleOsd, prevToggleOsd_)) {
        OsdOverlay::Instance().TogglePinned();
        LOG_INFO("[Hotkey] OSD pinned -> %s", OsdOverlay::Instance().IsPinned() ? "ON" : "OFF");
    }

    if (WasJustPressed(cfg.vkToggleDlssg, prevToggleDlssg_)) {
        cfg.dlssgMode = (cfg.dlssgMode == DLSSGModeSetting::Off)
                            ? DLSSGModeSetting::On
                            : DLSSGModeSetting::Off;
        ConfigManager::Instance().Update(cfg);
        LOG_INFO("[Hotkey] DLSS Frame Generation -> %s", ToString(cfg.dlssgMode));

        char msg[96]{};
        if (cfg.dlssgMode == DLSSGModeSetting::Off) {
            std::snprintf(msg, sizeof(msg), "DLSS Frame Gen: OFF");
        } else {
            std::snprintf(msg, sizeof(msg), "DLSS Frame Gen: ON (%ux)", cfg.numFramesToGenerate + 1u);
        }
        OsdOverlay::Instance().ShowNotification(msg);
    }

    if (WasJustPressed(cfg.vkCycleMfg, prevCycleMfg_)) {
        const auto status = StreamlineBridge::Instance().GetStatus();
        const uint32_t maxGen = status.maxGeneratedFrames > 0 ? status.maxGeneratedFrames : 1u;
        cfg.numFramesToGenerate = (cfg.numFramesToGenerate % maxGen) + 1u;
        ConfigManager::Instance().Update(cfg);
        LOG_INFO("[Hotkey] DLSS-G Multiplier -> %ux (numFramesToGenerate=%u, max=%u)",
                 cfg.numFramesToGenerate + 1u, cfg.numFramesToGenerate, maxGen);

        char msg[96]{};
        std::snprintf(msg, sizeof(msg), "DLSS-G Mnoznik: %ux (max %ux)",
                      cfg.numFramesToGenerate + 1u, maxGen + 1u);
        OsdOverlay::Instance().ShowNotification(msg);
    }

    if (WasJustPressed(cfg.vkCycleReflexMode, prevCycleReflex_)) {
        const uint32_t next = (static_cast<uint32_t>(cfg.reflexMode) + 1u) % 4u;
        cfg.reflexMode = static_cast<ReflexModeSetting>(next);
        ConfigManager::Instance().Update(cfg);
        LOG_INFO("[Hotkey] Reflex Mode -> %s", ToString(cfg.reflexMode));

        char msg[128]{};
        std::snprintf(msg, sizeof(msg), "Reflex -> %s", ToString(cfg.reflexMode));
        OsdOverlay::Instance().ShowNotification(msg);
    }

    if (WasJustPressed(cfg.vkReloadConfig, prevReload_)) {
        ConfigManager::Instance().Reload();
        LOG_INFO("[Hotkey] Reloaded RDR2_DLSSG_Reflex2.ini");
        OsdOverlay::Instance().ShowNotification("Przeladowano RDR2_DLSSG_Reflex2.ini");
    }
}

} // namespace rdr2mod
