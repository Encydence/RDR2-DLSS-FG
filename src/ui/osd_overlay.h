#pragma once

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace rdr2mod {

// Minimalist monochrome click-through Win32 per-pixel alpha OSD overlay (GDI+ + UpdateLayeredWindow).
// Renders in the top-right corner, auto-scales smoothly with game resolution (1080p -> 4K+),
// fades in/out cleanly on mode changes (F9-F12), and can be pinned/unpinned with F8.
class OsdOverlay {
public:
    static OsdOverlay& Instance();

    void AttachToGameWindow(HWND gameHwnd);
    void Shutdown();

    void ShowNotification(const std::string& message, uint32_t durationMs = 3800);
    void UpdateMetrics(float nativeFps, float fgFps, float avgPcLatencyMs);
    void TogglePinned();
    void SetPinned(bool pinned);
    bool IsPinned() const { return pinned_.load(); }

private:
    OsdOverlay() = default;
    ~OsdOverlay();

    void ThreadMain();
    void RenderMonochromeCard(HWND hwnd, int x, int y, int width, int height, BYTE globalAlpha);
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    std::mutex mutex_;
    std::atomic<bool> running_{false};
    std::atomic<bool> pinned_{false};
    std::atomic<HWND> gameHwnd_{nullptr};
    std::atomic<uint64_t> visibleUntilTick_{0};
    std::atomic<uint64_t> toastUntilTick_{0};
    std::atomic<bool> dirty_{true};
    std::atomic<float> uiScale_{1.0f};
    std::atomic<float> nativeFps_{0.0f};
    std::atomic<float> fgFps_{0.0f};
    std::atomic<float> pcLatencyMs_{-1.0f};

    std::string lastBannerText_;
    std::thread uiThread_;
    HWND overlayHwnd_ = nullptr;
};

} // namespace rdr2mod
