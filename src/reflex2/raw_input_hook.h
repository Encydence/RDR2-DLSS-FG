#pragma once

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <mutex>

namespace rdr2mod {

struct RawMouseSnapshot {
    int32_t deltaX = 0;
    int32_t deltaY = 0;
    uint64_t latestQpcTimestamp = 0;
    bool hasFreshInput = false;
};

// Subclasses the RDR2 HWND to sample WM_INPUT (Raw Input mouse) with QPC timestamps
// right up until Present, feeding NVIDIA PCL eInputSample markers and Reflex 2 Frame Warp.
class RawInputHook {
public:
    static RawInputHook& Instance();

    void AttachToWindow(HWND hwnd);
    void Detach();

    RawMouseSnapshot ConsumeSnapshot();

private:
    RawInputHook() = default;

    static LRESULT CALLBACK SubclassWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void ProcessRawInput(HRAWINPUT rawInputHandle);

    std::mutex mutex_;
    HWND attachedHwnd_ = nullptr;
    WNDPROC origWndProc_ = nullptr;

    std::atomic<int32_t> accumX_{0};
    std::atomic<int32_t> accumY_{0};
    std::atomic<uint64_t> lastQpc_{0};
    std::atomic<bool> fresh_{false};
};

} // namespace rdr2mod
