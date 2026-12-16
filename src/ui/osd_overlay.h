#pragma once

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace rdr2mod {

// Lightweight click-through Win32 layered HUD toast rendered on a dedicated UI thread.
// Shows DLSS Frame Generation (ON/OFF + 2x/3x/4x) and Reflex / Reflex 2 status whenever
// modes change via hotkeys (F9-F12), or stays pinned when toggled with F8.
class OsdOverlay {
public:
    static OsdOverlay& Instance();

    void AttachToGameWindow(HWND gameHwnd);
    void Shutdown();

    void ShowNotification(const std::string& message, uint32_t durationMs = 4500);
    void TogglePinned();
    bool IsPinned() const { return pinned_.load(); }

private:
    OsdOverlay() = default;
    ~OsdOverlay();

    void ThreadMain();
    void PaintOverlay(HDC hdc, int width, int height);
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    std::mutex mutex_;
    std::atomic<bool> running_{false};
    std::atomic<bool> pinned_{false};
    std::atomic<HWND> gameHwnd_{nullptr};
    std::atomic<uint64_t> visibleUntilTick_{0};
    std::atomic<bool> dirty_{true};
    std::atomic<float> uiScale_{1.0f};

    std::string lastBannerText_;
    std::thread uiThread_;
    HWND overlayHwnd_ = nullptr;
};

} // namespace rdr2mod
