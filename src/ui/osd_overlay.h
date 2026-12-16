#pragma once

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace rdr2mod {

// Apple "Liquid Glass" styled click-through Win32 per-pixel alpha OSD overlay (GDI+ + UpdateLayeredWindow).
// Renders in the top-right corner, auto-scales smoothly with game resolution (up to 4K+),
// fades in/out smoothly on mode changes (F9-F12), and can be pinned/unpinned with F8.
class OsdOverlay {
public:
    static OsdOverlay& Instance();

    void AttachToGameWindow(HWND gameHwnd);
    void Shutdown();

    void ShowNotification(const std::string& message, uint32_t durationMs = 4200);
    void TogglePinned();
    void SetPinned(bool pinned);
    bool IsPinned() const { return pinned_.load(); }

private:
    OsdOverlay() = default;
    ~OsdOverlay();

    void ThreadMain();
    void RenderLiquidGlassToLayeredWindow(HWND hwnd, int x, int y, int width, int height, BYTE globalAlpha);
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
