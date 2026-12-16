#include "ui/osd_overlay.h"
#include "core/config.h"
#include "core/logger.h"
#include "hooks/ngx_interceptor.h"
#include "streamline/streamline_bridge.h"

#include <cstdio>
#include <cwchar>

namespace rdr2mod {

namespace {

constexpr wchar_t kOverlayClassName[] = L"RDR2_DLSSG_Reflex2_OSD_Class";
constexpr int kOverlayWidth  = 430;
constexpr int kOverlayHeight = 114;
constexpr int kOverlayMargin = 18;

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

} // namespace

OsdOverlay& OsdOverlay::Instance() {
    static OsdOverlay instance;
    return instance;
}

OsdOverlay::~OsdOverlay() {
    Shutdown();
}

void OsdOverlay::AttachToGameWindow(HWND gameHwnd) {
    gameHwnd_.store(gameHwnd);
    if (!running_.exchange(true)) {
        uiThread_ = std::thread(&OsdOverlay::ThreadMain, this);
    }
    dirty_.store(true);
}

void OsdOverlay::Shutdown() {
    if (!running_.exchange(false)) {
        return;
    }
    if (overlayHwnd_) {
        PostMessageW(overlayHwnd_, WM_CLOSE, 0, 0);
    }
    if (uiThread_.joinable()) {
        uiThread_.join();
    }
    overlayHwnd_ = nullptr;
}

void OsdOverlay::ShowNotification(const std::string& message, uint32_t durationMs) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        lastBannerText_ = message;
    }
    visibleUntilTick_.store(GetTickCount64() + durationMs);
    dirty_.store(true);
}

void OsdOverlay::TogglePinned() {
    const bool nowPinned = !pinned_.load();
    pinned_.store(nowPinned);
    ShowNotification(nowPinned ? "OSD: Przypiety (F8 aby ukryc)" : "OSD: Auto-ukrywanie (4.5s)", 2500);
}

LRESULT CALLBACK OsdOverlay::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        Instance().PaintOverlay(hdc, rc.right - rc.left, rc.bottom - rc.top);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_ERASEBKGND) {
        return 1;
    }
    if (msg == WM_NCHITTEST) {
        return HTTRANSPARENT;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void OsdOverlay::PaintOverlay(HDC hdc, int width, int height) {
    // Double-buffered GDI render for flicker-free text
    HDC memDC = CreateCompatibleDC(hdc);
    HBITMAP memBmp = CreateCompatibleBitmap(hdc, width, height);
    HGDIOBJ oldBmp = SelectObject(memDC, memBmp);

    // Background card
    HBRUSH bgBrush = CreateSolidBrush(RGB(16, 20, 28));
    HPEN borderPen = CreatePen(PS_SOLID, 2, RGB(58, 130, 246));
    HGDIOBJ oldBrush = SelectObject(memDC, bgBrush);
    HGDIOBJ oldPen = SelectObject(memDC, borderPen);
    Rectangle(memDC, 0, 0, width, height);

    SetBkMode(memDC, TRANSPARENT);

    HFONT fontTitle = CreateFontW(17, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    HFONT fontBody = CreateFontW(16, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    HFONT fontSmall = CreateFontW(13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    const ModConfig cfg = ConfigManager::Instance().GetSnapshot();
    const StreamlineRuntimeStatus slStatus = StreamlineBridge::Instance().GetStatus();
    const bool ngxCaptured = NGXInterceptor::Instance().HasCapturedFrames();

    std::string bannerMsg;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        bannerMsg = lastBannerText_;
    }

    // Header
    HGDIOBJ oldFont = SelectObject(memDC, fontTitle);
    SetTextColor(memDC, RGB(230, 238, 250));
    std::wstring header = L"RDR2 DLSS-G + Reflex 2";
    if (!bannerMsg.empty()) {
        header += L"  |  " + Utf8ToWide(bannerMsg);
    }
    RECT rcHeader{12, 8, width - 12, 30};
    DrawTextW(memDC, header.c_str(), -1, &rcHeader, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    // Line 1: DLSS Frame Generation status
    SelectObject(memDC, fontBody);
    std::wstring fgLabel = L"DLSS Frame Gen: ";
    std::wstring fgVal;
    COLORREF fgColor = RGB(180, 185, 195);

    if (cfg.dlssgMode == DLSSGModeSetting::Off) {
        fgVal = L"OFF";
        fgColor = RGB(248, 113, 113); // soft red
    } else if (!slStatus.dlssgSupported) {
        fgVal = L"UNSUPPORTED (sprawdz HAGS / DLL)";
        fgColor = RGB(251, 146, 60); // orange
    } else {
        wchar_t modeBuf[64]{};
        if (cfg.dlssgMode == DLSSGModeSetting::Dynamic) {
            swprintf_s(modeBuf, L"ON (Dynamic)");
        } else {
            swprintf_s(modeBuf, L"ON (%ux)", cfg.numFramesToGenerate + 1u);
        }
        fgVal = modeBuf;
        if (slStatus.dlssgCurrentlyActive) {
            fgVal += L"  [ACTIVE]";
            fgColor = RGB(74, 222, 128); // bright green
        } else if (!ngxCaptured) {
            fgVal += L"  [CZEKA NA DLSS W GRZE]";
            fgColor = RGB(250, 204, 21); // amber
        } else {
            fgVal += L"  [STANDBY]";
            fgColor = RGB(250, 204, 21);
        }
    }

    SetTextColor(memDC, RGB(175, 188, 205));
    RECT rcFgLbl{12, 34, 155, 56};
    DrawTextW(memDC, fgLabel.c_str(), -1, &rcFgLbl, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SetTextColor(memDC, fgColor);
    RECT rcFgVal{150, 34, width - 12, 56};
    DrawTextW(memDC, fgVal.c_str(), -1, &rcFgVal, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // Line 2: Reflex / Reflex 2 status
    std::wstring rfLabel = L"Reflex Mode: ";
    std::wstring rfVal;
    COLORREF rfColor = RGB(180, 185, 195);

    switch (cfg.reflexMode) {
        case ReflexModeSetting::Off:
            rfVal = (slStatus.dlssgCurrentlyActive) ? L"OFF (wymuszony Reflex 1 dla FG)" : L"OFF";
            rfColor = RGB(248, 113, 113);
            break;
        case ReflexModeSetting::LowLatency:
            rfVal = L"Reflex 1 (Low Latency)";
            rfColor = RGB(74, 222, 128);
            break;
        case ReflexModeSetting::LowLatencyWithBoost:
            rfVal = L"Reflex 1 + Boost";
            rfColor = RGB(74, 222, 128);
            break;
        case ReflexModeSetting::Reflex2FrameWarp:
            if (slStatus.latewarpCurrentlyActive) {
                rfVal = L"Reflex 2 Frame Warp  [ACTIVE]";
                rfColor = RGB(56, 189, 248); // cyan
            } else if (!slStatus.latewarpSupported) {
                rfVal = L"Reflex 2 (brak wsparcia -> Reflex 1+Boost)";
                rfColor = RGB(250, 204, 21);
            } else if (slStatus.dlssgCurrentlyActive && cfg.coexistencePolicy == CoexistencePolicy::PreferFrameGen) {
                rfVal = L"Reflex 2 (wstrzymany przez FG -> R1+Boost)";
                rfColor = RGB(250, 204, 21);
            } else {
                rfVal = L"Reflex 2 Frame Warp  [STANDBY]";
                rfColor = RGB(56, 189, 248);
            }
            break;
    }

    SetTextColor(memDC, RGB(175, 188, 205));
    RECT rcRfLbl{12, 58, 155, 80};
    DrawTextW(memDC, rfLabel.c_str(), -1, &rcRfLbl, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SetTextColor(memDC, rfColor);
    RECT rcRfVal{150, 58, width - 12, 80};
    DrawTextW(memDC, rfVal.c_str(), -1, &rcRfVal, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // Footer: Hotkeys hint
    SelectObject(memDC, fontSmall);
    SetTextColor(memDC, RGB(130, 145, 165));
    const wchar_t* footer = pinned_.load()
                                ? L"[F8] Ukryj OSD   [F9] DLSS-G   [F10] 2x-4x   [F11] Reflex   [F12] Reload"
                                : L"[F8] Przypnij    [F9] DLSS-G   [F10] 2x-4x   [F11] Reflex   [F12] Reload";
    RECT rcFoot{12, 86, width - 12, 106};
    DrawTextW(memDC, footer, -1, &rcFoot, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    BitBlt(hdc, 0, 0, width, height, memDC, 0, 0, SRCCOPY);

    SelectObject(memDC, oldFont);
    SelectObject(memDC, oldBrush);
    SelectObject(memDC, oldPen);
    SelectObject(memDC, oldBmp);

    DeleteObject(fontTitle);
    DeleteObject(fontBody);
    DeleteObject(fontSmall);
    DeleteObject(bgBrush);
    DeleteObject(borderPen);
    DeleteObject(memBmp);
    DeleteDC(memDC);
}

void OsdOverlay::ThreadMain() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &OsdOverlay::WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kOverlayClassName;
    RegisterClassExW(&wc);

    overlayHwnd_ = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        kOverlayClassName,
        L"RDR2_DLSSG_OSD",
        WS_POPUP,
        kOverlayMargin,
        kOverlayMargin,
        kOverlayWidth,
        kOverlayHeight,
        nullptr,
        nullptr,
        wc.hInstance,
        nullptr);

    if (!overlayHwnd_) {
        LOG_WARN("Failed to create OSD overlay window (error=%lu).", GetLastError());
        running_.store(false);
        return;
    }

    SetLayeredWindowAttributes(overlayHwnd_, 0, 228, LWA_ALPHA);
    LOG_INFO("In-game OSD status overlay initialized (F8 to pin/unpin).");

    bool currentlyShown = false;
    uint64_t lastRepaintTick = 0;

    while (running_.load()) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                running_.store(false);
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        if (!running_.load()) {
            break;
        }

        const HWND targetHwnd = gameHwnd_.load();
        const HWND fgHwnd = GetForegroundWindow();
        const bool gameFocused = (targetHwnd != nullptr) &&
                                 (fgHwnd == targetHwnd || fgHwnd == overlayHwnd_) &&
                                 !IsIconic(targetHwnd);

        const uint64_t now = GetTickCount64();
        const bool wantVisible = gameFocused && (pinned_.load() || now < visibleUntilTick_.load());

        if (wantVisible) {
            RECT gameRect{};
            int x = kOverlayMargin;
            int y = kOverlayMargin;
            if (targetHwnd && GetWindowRect(targetHwnd, &gameRect)) {
                x = gameRect.left + kOverlayMargin;
                y = gameRect.top + kOverlayMargin;
            }

            if (!currentlyShown) {
                SetWindowPos(overlayHwnd_, HWND_TOPMOST, x, y, kOverlayWidth, kOverlayHeight,
                             SWP_NOACTIVATE | SWP_SHOWWINDOW);
                currentlyShown = true;
                dirty_.store(true);
            } else {
                SetWindowPos(overlayHwnd_, HWND_TOPMOST, x, y, kOverlayWidth, kOverlayHeight,
                             SWP_NOACTIVATE | SWP_NOSIZE);
            }

            if (dirty_.exchange(false) || (now - lastRepaintTick) >= 250) {
                InvalidateRect(overlayHwnd_, nullptr, FALSE);
                UpdateWindow(overlayHwnd_);
                lastRepaintTick = now;
            }
        } else if (currentlyShown) {
            ShowWindow(overlayHwnd_, SW_HIDE);
            currentlyShown = false;
        }

        Sleep(33);
    }

    if (overlayHwnd_) {
        DestroyWindow(overlayHwnd_);
        overlayHwnd_ = nullptr;
    }
    UnregisterClassW(kOverlayClassName, wc.hInstance);
}

} // namespace rdr2mod
