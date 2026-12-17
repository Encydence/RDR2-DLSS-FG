#include "ui/osd_overlay.h"
#include "core/config.h"
#include "core/logger.h"
#include "hooks/ngx_interceptor.h"
#include "streamline/streamline_bridge.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>

// GDI+ headers on Windows SDK require min/max in scope even when NOMINMAX is defined.
using std::min;
using std::max;
#include <objidl.h>
#include <gdiplus.h>

namespace rdr2mod {

namespace {

constexpr wchar_t kOverlayClassName[] = L"RDR2_DLSS_FG_OSD";
constexpr int kBaseCardWidth    = 448;
constexpr int kBaseCardHeight   = 118;
constexpr int kBaseShadowPad    = 10;
constexpr int kBaseScreenMargin = 20;

int ScalePx(float basePx, float scale) {
    return static_cast<int>(std::lround(basePx * scale));
}

float ScaleF(float basePx, float scale) {
    return basePx * scale;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

void AddRoundedRect(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float r) {
    const float d = std::min(r * 2.0f, std::min(w, h));
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

void DrawMonochromeBadge(
    Gdiplus::Graphics& g,
    const Gdiplus::Font& font,
    const std::wstring& text,
    float rightEdgeX,
    float centerY,
    float scale,
    bool active) {
    Gdiplus::RectF textBounds{};
    g.MeasureString(text.c_str(), -1, &font, Gdiplus::PointF(0.0f, 0.0f), &textBounds);

    const float padH = ScaleF(9.0f, scale);
    const float dotSize = ScaleF(5.5f, scale);
    const float dotGap = ScaleF(6.0f, scale);
    const float badgeH = ScaleF(22.0f, scale);
    const float badgeW = std::max(ScaleF(52.0f, scale), textBounds.Width + padH * 2.0f + dotSize + dotGap);
    const float badgeX = rightEdgeX - badgeW;
    const float badgeY = centerY - badgeH * 0.5f;

    Gdiplus::GraphicsPath path;
    AddRoundedRect(path, badgeX, badgeY, badgeW, badgeH, ScaleF(6.0f, scale));

    const Gdiplus::Color bgColor = active ? Gdiplus::Color(28, 255, 255, 255) : Gdiplus::Color(12, 255, 255, 255);
    const Gdiplus::Color borderColor = active ? Gdiplus::Color(70, 255, 255, 255) : Gdiplus::Color(28, 255, 255, 255);
    const Gdiplus::Color textColor = active ? Gdiplus::Color(248, 250, 250, 252) : Gdiplus::Color(150, 180, 180, 188);

    Gdiplus::SolidBrush fillBrush(bgColor);
    g.FillPath(&fillBrush, &path);

    Gdiplus::Pen borderPen(borderColor, std::max(1.0f, ScaleF(1.0f, scale)));
    g.DrawPath(&borderPen, &path);

    // Status indicator dot: solid crisp white when active, subtle hollow ring when inactive
    const float dotX = badgeX + padH;
    const float dotY = centerY - dotSize * 0.5f;
    if (active) {
        Gdiplus::SolidBrush dotBrush(Gdiplus::Color(250, 255, 255, 255));
        g.FillEllipse(&dotBrush, dotX, dotY, dotSize, dotSize);
    } else {
        Gdiplus::Pen dotPen(Gdiplus::Color(125, 180, 180, 188), std::max(1.0f, ScaleF(1.1f, scale)));
        g.DrawEllipse(&dotPen, dotX, dotY, dotSize, dotSize);
    }

    Gdiplus::SolidBrush txtBrush(textColor);
    Gdiplus::StringFormat fmt;
    fmt.SetAlignment(Gdiplus::StringAlignmentNear);
    fmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    Gdiplus::RectF txtRect(dotX + dotSize + dotGap - ScaleF(1.0f, scale), badgeY, badgeW - padH - dotSize - dotGap, badgeH);
    g.DrawString(text.c_str(), -1, &font, txtRect, &fmt, &txtBrush);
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
    pinned_.store(ConfigManager::Instance().GetSnapshot().osdPinned);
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
    const uint64_t now = GetTickCount64();
    visibleUntilTick_.store(now + durationMs);
    toastUntilTick_.store(now + 2400);
    dirty_.store(true);
}

void OsdOverlay::UpdateMetrics(float nativeFps, float fgFps, float avgPcLatencyMs) {
    nativeFps_.store(nativeFps, std::memory_order_relaxed);
    fgFps_.store(fgFps, std::memory_order_relaxed);
    if (avgPcLatencyMs >= 0.0f) {
        pcLatencyMs_.store(avgPcLatencyMs, std::memory_order_relaxed);
    }
    dirty_.store(true);
}

void OsdOverlay::TogglePinned() {
    const bool nowPinned = !pinned_.load();
    pinned_.store(nowPinned);
    ShowNotification(nowPinned ? "Pinned" : "Auto-hide", 2200);
}

void OsdOverlay::SetPinned(bool pinned) {
    pinned_.store(pinned);
    dirty_.store(true);
}

LRESULT CALLBACK OsdOverlay::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCHITTEST) {
        return HTTRANSPARENT;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void OsdOverlay::RenderMonochromeCard(HWND hwnd, int x, int y, int width, int height, BYTE globalAlpha) {
    if (!hwnd || width <= 0 || height <= 0) {
        return;
    }

    HDC screenDC = GetDC(nullptr);
    HDC memDC = CreateCompatibleDC(screenDC);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(memDC, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib) {
        DeleteDC(memDC);
        ReleaseDC(nullptr, screenDC);
        return;
    }

    HGDIOBJ oldBmp = SelectObject(memDC, dib);

    {
        Gdiplus::Graphics g(memDC);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
        g.SetCompositingQuality(Gdiplus::CompositingQualityHighQuality);
        g.Clear(Gdiplus::Color(0, 0, 0, 0));

        const float s = uiScale_.load();
        const float pad = ScaleF(static_cast<float>(kBaseShadowPad), s);
        const float cardX = pad;
        const float cardY = pad * 0.6f;
        const float cardW = static_cast<float>(width) - pad * 2.0f;
        const float cardH = static_cast<float>(height) - pad * 2.0f;
        const float radius = ScaleF(10.0f, s);

        // Subtle soft shadow
        for (int i = 2; i >= 1; --i) {
            const float spread = ScaleF(static_cast<float>(i) * 2.2f, s);
            const float yOff = ScaleF(static_cast<float>(i) * 1.5f, s);
            Gdiplus::GraphicsPath shadowPath;
            AddRoundedRect(shadowPath, cardX - spread * 0.5f, cardY + yOff, cardW + spread, cardH + spread * 0.25f, radius + spread * 0.3f);
            Gdiplus::SolidBrush sb(Gdiplus::Color(static_cast<BYTE>(28 - i * 8), 0, 0, 0));
            g.FillPath(&sb, &shadowPath);
        }

        // Clean matte charcoal card
        Gdiplus::GraphicsPath cardPath;
        AddRoundedRect(cardPath, cardX, cardY, cardW, cardH, radius);

        Gdiplus::SolidBrush bodyBrush(Gdiplus::Color(218, 13, 13, 15));
        g.FillPath(&bodyBrush, &cardPath);

        // Crisp 1px monochrome hairline border
        Gdiplus::Pen borderPen(Gdiplus::Color(44, 255, 255, 255), std::max(1.0f, ScaleF(1.0f, s)));
        g.DrawPath(&borderPen, &cardPath);

        // Typography (UnitPixel avoids Windows DPI double-scaling on 4K displays!)
        Gdiplus::FontFamily fontFamily(L"Segoe UI");
        Gdiplus::Font fontTitle(&fontFamily, ScaleF(14.5f, s), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::Font fontToast(&fontFamily, ScaleF(12.5f, s), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::Font fontLabel(&fontFamily, ScaleF(13.5f, s), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::Font fontBadge(&fontFamily, ScaleF(12.0f, s), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
        Gdiplus::Font fontFoot(&fontFamily, ScaleF(10.8f, s), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);

        const ModConfig cfg = ConfigManager::Instance().GetSnapshot();
        const StreamlineRuntimeStatus slStatus = StreamlineBridge::Instance().GetStatus();
        const bool ngxCaptured = NGXInterceptor::Instance().HasCapturedFrames();

        std::string bannerMsg;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            bannerMsg = lastBannerText_;
        }

        const float padX = ScaleF(15.0f, s);
        const float leftX = cardX + padX;
        const float rightX = cardX + cardW - padX;

        Gdiplus::StringFormat fmtLeft;
        fmtLeft.SetAlignment(Gdiplus::StringAlignmentNear);
        fmtLeft.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        fmtLeft.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
        fmtLeft.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);

        Gdiplus::StringFormat fmtRight;
        fmtRight.SetAlignment(Gdiplus::StringAlignmentFar);
        fmtRight.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        fmtRight.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
        fmtRight.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);

        // Header
        Gdiplus::SolidBrush titleBrush(Gdiplus::Color(242, 244, 244, 248));
        Gdiplus::RectF rcTitle(leftX, cardY + ScaleF(8.0f, s), cardW * 0.34f, ScaleF(22.0f, s));
        g.DrawString(L"RDR2  \u00B7  DLSS-FG", -1, &fontTitle, rcTitle, &fmtLeft, &titleBrush);

        // Header right side: avg PC latency (left of FPS) + native/FG FPS + Pinned/Toast status
        const float latMs = pcLatencyMs_.load(std::memory_order_relaxed);
        const float natFps = nativeFps_.load(std::memory_order_relaxed);
        const float outFps = fgFps_.load(std::memory_order_relaxed);
        const bool showToast = !bannerMsg.empty() && (GetTickCount64() < toastUntilTick_.load());

        std::wstring rightHeader;
        auto appendSegment = [&](const std::wstring& seg) {
            if (seg.empty()) return;
            if (!rightHeader.empty()) {
                rightHeader += L" \u00B7 ";
            }
            rightHeader += seg;
        };

        if (latMs >= 0.05f) {
            wchar_t latBuf[32]{};
            swprintf_s(latBuf, L"%.1f ms", latMs);
            appendSegment(latBuf);
        }

        if (natFps >= 0.5f) {
            wchar_t fpsBuf[48]{};
            const int nInt = static_cast<int>(std::lround(natFps));
            const int fInt = static_cast<int>(std::lround(outFps));
            swprintf_s(fpsBuf, L"%d/%d FPS", nInt, fInt);
            appendSegment(fpsBuf);
        }

        if (showToast) {
            appendSegment(Utf8ToWide(bannerMsg));
        } else if (pinned_.load()) {
            appendSegment(L"Pinned");
        }

        if (!rightHeader.empty()) {
            Gdiplus::SolidBrush toastBrush(Gdiplus::Color(186, 192, 192, 200));
            Gdiplus::RectF rcToast(cardX + cardW * 0.35f, cardY + ScaleF(8.0f, s), cardW * 0.65f - padX, ScaleF(22.0f, s));
            g.DrawString(rightHeader.c_str(), -1, &fontToast, rcToast, &fmtRight, &toastBrush);
        }

        // Minimal divider
        const float divY = cardY + ScaleF(34.0f, s);
        Gdiplus::Pen divPen(Gdiplus::Color(24, 255, 255, 255), std::max(1.0f, ScaleF(1.0f, s)));
        g.DrawLine(&divPen, leftX, divY, rightX, divY);

        Gdiplus::SolidBrush labelBrush(Gdiplus::Color(185, 185, 185, 194));

        // Row 1: Frame Generation
        const float row1Y = cardY + ScaleF(52.0f, s);
        Gdiplus::RectF rcLbl1(leftX, row1Y - ScaleF(11.0f, s), ScaleF(175.0f, s), ScaleF(22.0f, s));
        g.DrawString(L"Frame Generation", -1, &fontLabel, rcLbl1, &fmtLeft, &labelBrush);

        if (cfg.dlssgMode == DLSSGModeSetting::Off) {
            DrawMonochromeBadge(g, fontBadge, L"OFF", rightX, row1Y, s, false);
        } else if (!slStatus.dlssgSupported) {
            DrawMonochromeBadge(g, fontBadge, L"UNSUPPORTED", rightX, row1Y, s, false);
        } else {
            wchar_t badgeBuf[48]{};
            if (cfg.dlssgMode == DLSSGModeSetting::Dynamic) {
                swprintf_s(badgeBuf, L"ON  Dynamic");
            } else {
                swprintf_s(badgeBuf, L"ON  %u\u00D7", cfg.numFramesToGenerate + 1u);
            }
            if (slStatus.dlssgCurrentlyActive) {
                DrawMonochromeBadge(g, fontBadge, badgeBuf, rightX, row1Y, s, true);
            } else {
                std::wstring waitTxt = ngxCaptured ? (std::wstring(badgeBuf) + L"  Standby") : L"Waiting for DLSS";
                DrawMonochromeBadge(g, fontBadge, waitTxt, rightX, row1Y, s, false);
            }
        }

        // Row 2: NVIDIA Reflex
        const float row2Y = cardY + ScaleF(81.0f, s);
        Gdiplus::RectF rcLbl2(leftX, row2Y - ScaleF(11.0f, s), ScaleF(175.0f, s), ScaleF(22.0f, s));
        g.DrawString(L"NVIDIA Reflex", -1, &fontLabel, rcLbl2, &fmtLeft, &labelBrush);

        const bool fgEnabled = (cfg.dlssgMode != DLSSGModeSetting::Off) && slStatus.dlssgSupported;
        const ReflexModeSetting effectiveReflex =
            (fgEnabled && cfg.reflexMode == ReflexModeSetting::Off)
                ? ReflexModeSetting::LowLatency
                : cfg.reflexMode;

        switch (effectiveReflex) {
            case ReflexModeSetting::Off:
                DrawMonochromeBadge(g, fontBadge, L"OFF", rightX, row2Y, s, false);
                break;
            case ReflexModeSetting::LowLatency:
                DrawMonochromeBadge(g, fontBadge, L"ON", rightX, row2Y, s, true);
                break;
            case ReflexModeSetting::LowLatencyWithBoost:
                DrawMonochromeBadge(g, fontBadge, L"ON + Boost", rightX, row2Y, s, true);
                break;
        }

        // Clean compact footer
        Gdiplus::SolidBrush footBrush(Gdiplus::Color(125, 165, 165, 174));
        const wchar_t* footer = pinned_.load()
                                    ? L"F8 Hide  \u00B7  F9 FG  \u00B7  F10 2\u00D7\u20136\u00D7  \u00B7  F11 Reflex  \u00B7  F12 Reload"
                                    : L"F8 Pin  \u00B7  F9 FG  \u00B7  F10 2\u00D7\u20136\u00D7  \u00B7  F11 Reflex  \u00B7  F12 Reload";
        Gdiplus::RectF rcFoot(leftX, cardY + ScaleF(97.0f, s), cardW - padX * 2.0f, ScaleF(16.0f, s));
        g.DrawString(footer, -1, &fontFoot, rcFoot, &fmtLeft, &footBrush);
    }

    POINT ptDst{x, y};
    SIZE szWnd{width, height};
    POINT ptSrc{0, 0};
    BLENDFUNCTION blend{};
    blend.BlendOp = AC_SRC_OVER;
    blend.BlendFlags = 0;
    blend.SourceConstantAlpha = globalAlpha;
    blend.AlphaFormat = AC_SRC_ALPHA;

    UpdateLayeredWindow(hwnd, screenDC, &ptDst, &szWnd, memDC, &ptSrc, 0, &blend, ULW_ALPHA);

    SelectObject(memDC, oldBmp);
    DeleteObject(dib);
    DeleteDC(memDC);
    ReleaseDC(nullptr, screenDC);
}

void OsdOverlay::ThreadMain() {
    Gdiplus::GdiplusStartupInput gdipInput{};
    ULONG_PTR gdipToken = 0;
    if (Gdiplus::GdiplusStartup(&gdipToken, &gdipInput, nullptr) != Gdiplus::Ok) {
        LOG_WARN("GdiplusStartup failed; OSD overlay disabled.");
        running_.store(false);
        return;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &OsdOverlay::WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kOverlayClassName;
    RegisterClassExW(&wc);

    const int initW = kBaseCardWidth + kBaseShadowPad * 2;
    const int initH = kBaseCardHeight + kBaseShadowPad * 2;

    overlayHwnd_ = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        kOverlayClassName,
        L"RDR2_DLSS_FG_OSD",
        WS_POPUP,
        0,
        0,
        initW,
        initH,
        nullptr,
        nullptr,
        wc.hInstance,
        nullptr);

    if (!overlayHwnd_) {
        LOG_WARN("Failed to create OSD window (error=%lu).", GetLastError());
        Gdiplus::GdiplusShutdown(gdipToken);
        running_.store(false);
        return;
    }

    LOG_INFO("In-game OSD initialized (top-right, auto-scaled, F8 to pin/unpin).");

    bool windowShown = false;
    float currentAlpha = 0.0f;
    uint64_t lastTick = GetTickCount64();
    uint64_t lastContentPaint = 0;
    int lastW = 0;
    int lastH = 0;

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

        const uint64_t now = GetTickCount64();
        const float dtSec = std::clamp(static_cast<float>(now - lastTick) / 1000.0f, 0.001f, 0.1f);
        lastTick = now;

        const HWND targetHwnd = gameHwnd_.load();
        const HWND fgHwnd = GetForegroundWindow();
        const bool gameFocused = (targetHwnd != nullptr) &&
                                 (fgHwnd == targetHwnd || fgHwnd == overlayHwnd_) &&
                                 !IsIconic(targetHwnd);

        const bool wantVisible = gameFocused && (pinned_.load() || now < visibleUntilTick_.load());

        const float prevAlpha = currentAlpha;
        if (wantVisible) {
            currentAlpha = std::min(1.0f, currentAlpha + dtSec / 0.15f);
        } else {
            currentAlpha = std::max(0.0f, currentAlpha - dtSec / 0.24f);
        }

        const bool alphaAnimating = (std::fabs(currentAlpha - prevAlpha) > 0.001f);

        if (currentAlpha > 0.01f) {
            RECT gameRect{};
            int gameH = 1080;
            int rightEdge = GetSystemMetrics(SM_CXSCREEN);
            int topEdge = 0;
            if (targetHwnd && GetWindowRect(targetHwnd, &gameRect)) {
                gameH = std::max(480L, gameRect.bottom - gameRect.top);
                rightEdge = gameRect.right;
                topEdge = gameRect.top;
            }

            const float scale = std::clamp(static_cast<float>(gameH) / 1080.0f, 1.0f, 2.5f);
            uiScale_.store(scale);

            const int curW = ScalePx(static_cast<float>(kBaseCardWidth + kBaseShadowPad * 2), scale);
            const int curH = ScalePx(static_cast<float>(kBaseCardHeight + kBaseShadowPad * 2), scale);
            const int margin = ScalePx(static_cast<float>(kBaseScreenMargin), scale);
            const int shadowPad = ScalePx(static_cast<float>(kBaseShadowPad), scale);

            const int x = rightEdge - curW - margin + shadowPad;
            const int y = topEdge + margin - static_cast<int>(shadowPad * 0.6f);

            const bool sizeChanged = (curW != lastW || curH != lastH);
            const bool needRedraw = !windowShown || sizeChanged || alphaAnimating ||
                                    dirty_.exchange(false) || (now - lastContentPaint) >= 250;

            if (needRedraw) {
                const BYTE alphaByte = static_cast<BYTE>(std::clamp(std::lround(currentAlpha * 255.0f), 0L, 255L));
                RenderMonochromeCard(overlayHwnd_, x, y, curW, curH, alphaByte);
                lastW = curW;
                lastH = curH;
                lastContentPaint = now;
            }

            if (!windowShown) {
                SetWindowPos(overlayHwnd_, HWND_TOPMOST, x, y, curW, curH,
                             SWP_NOACTIVATE | SWP_SHOWWINDOW);
                windowShown = true;
            }
        } else if (windowShown) {
            ShowWindow(overlayHwnd_, SW_HIDE);
            windowShown = false;
        }

        Sleep(alphaAnimating ? 16 : 33);
    }

    if (overlayHwnd_) {
        DestroyWindow(overlayHwnd_);
        overlayHwnd_ = nullptr;
    }
    UnregisterClassW(kOverlayClassName, wc.hInstance);
    Gdiplus::GdiplusShutdown(gdipToken);
}

} // namespace rdr2mod
