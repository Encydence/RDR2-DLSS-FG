#pragma once

#include <cstdint>

namespace rdr2mod {

class HotkeyManager {
public:
    static HotkeyManager& Instance();
    void Poll();

private:
    HotkeyManager() = default;
    bool WasJustPressed(uint32_t vk, bool& prevState);

    bool prevCycleMvPreset_ = false;
    bool prevToggleOsd_ = false;
    bool prevToggleDlssg_ = false;
    bool prevCycleMfg_ = false;
    bool prevCycleReflex_ = false;
    bool prevReload_ = false;
};

} // namespace rdr2mod
