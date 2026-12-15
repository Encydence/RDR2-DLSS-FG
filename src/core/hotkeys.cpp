#include "core/hotkeys.h"
#include "core/config.h"
#include "core/logger.h"
#include "streamline/streamline_bridge.h"

#include <Windows.h>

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

    if (WasJustPressed(cfg.vkToggleDlssg, prevToggleDlssg_)) {
        cfg.dlssgMode = (cfg.dlssgMode == DLSSGModeSetting::Off)
                            ? DLSSGModeSetting::On
                            : DLSSGModeSetting::Off;
        ConfigManager::Instance().Update(cfg);
        LOG_INFO("[Hotkey] DLSS Frame Generation -> %s", ToString(cfg.dlssgMode));
    }

    if (WasJustPressed(cfg.vkCycleMfg, prevCycleMfg_)) {
        const auto status = StreamlineBridge::Instance().GetStatus();
        const uint32_t maxGen = status.maxGeneratedFrames > 0 ? status.maxGeneratedFrames : 1u;
        cfg.numFramesToGenerate = (cfg.numFramesToGenerate % maxGen) + 1u;
        ConfigManager::Instance().Update(cfg);
        LOG_INFO("[Hotkey] DLSS-G Multiplier -> %ux (numFramesToGenerate=%u, max=%u)",
                 cfg.numFramesToGenerate + 1u, cfg.numFramesToGenerate, maxGen);
    }

    if (WasJustPressed(cfg.vkCycleReflexMode, prevCycleReflex_)) {
        const uint32_t next = (static_cast<uint32_t>(cfg.reflexMode) + 1u) % 4u;
        cfg.reflexMode = static_cast<ReflexModeSetting>(next);
        ConfigManager::Instance().Update(cfg);
        LOG_INFO("[Hotkey] Reflex Mode -> %s", ToString(cfg.reflexMode));
    }

    if (WasJustPressed(cfg.vkReloadConfig, prevReload_)) {
        ConfigManager::Instance().Reload();
        LOG_INFO("[Hotkey] Reloaded RDR2_DLSSG_Reflex2.ini");
    }
}

} // namespace rdr2mod
