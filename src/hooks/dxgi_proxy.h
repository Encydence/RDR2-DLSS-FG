#pragma once

#include <Windows.h>
#include <dxgi1_6.h>

namespace rdr2mod {

class DXGIProxy {
public:
    static bool LoadSystemDXGI();
    static void UnloadSystemDXGI();
    static HMODULE GetSystemDXGIModule();
};

} // namespace rdr2mod
