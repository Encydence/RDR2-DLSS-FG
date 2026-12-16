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

constexpr wchar_t kOverlayClassName[] = L"RDR2_DLSSG_Reflex2_LiquidGlass_OSD";
constexpr int kBaseCardWidth   = 410;
constexpr int kBaseCardHeight  = 134;
constexpr int kBaseShadowPad   = 14;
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

void DrawGlassPill(
    Gdiplus::Graphics& g,
    const Gdiplus::Font& font,
    const std::wstring& text,
    float rightEdgeX,
    float centerY,
    float scale,
    Gdiplus::Color fillTop,
    Gdiplus::Color fillBottom,
    Gdiplus::Color borderColor,
    Gdiplus::Color dotColor,
    Gdiplus::Color textColor) {
    Gdiplus::RectF textBounds{};
    g.MeasureString(text.c_str(), -1, &font, Gdiplus::PointF(0.0f, 0.0f), &textBounds);

    const float padH = ScaleF(11.0f, scale);
    const float dotSize = ScaleF(6.5f, scale);
    const float dotGap = ScaleF(6.5f, scale);
    const float pillH = ScaleF(24.0f, scale);
    const float pillW = std::max(ScaleF(64.0f, scale), textBounds.Width + padH * 2.0f + dotSize + dotGap);
    const float pillX = rightEdgeX - pillW;
    const float pillY = centerY - pillH * 0.5f;

    Gdiplus::GraphicsPath pillPath;
    AddRoundedRect(pillPath, pillX, pillY, pillW, pillH, pillH * 0.5f);

    Gdiplus::LinearGradientBrush pillFill(
        Gdiplus::PointF(pillX, pillY),
        Gdiplus::PointF(pillX, pillY + pillH),
        fillTop,
        fillBottom);
    g.FillPath(&pillFill, &pillPath);

    // Subtle top specular highlight inside the pill
    Gdiplus::GraphicsState st = g.Save();
    g.SetClip(&pillPath);
    Gdiplus::LinearGradientBrush pillGloss(
        Gdiplus::PointF(pillX, pillY),
        Gdiplus::PointF(pillX, pillY + pillH * 0.55f),
        Gdiplus::Color(48, 255, 255, 255),
        Gdiplus::Color(0, 255, 255, 255));
    g.FillRectangle(&pillGloss, pillX, pillY, pillW, pillH * 0.55f);
    g.Restore(st);

    Gdiplus::Pen pillBorder(borderColor, std::max(1.0f, ScaleF(1.1f, scale)));
    g.DrawPath(&pillBorder, &pillPath);

    // Glowing status dot
    const float dotX = pillX + padH;
    const float dotY = centerY - dotSize * 0.5f;
    Gdiplus::SolidBrush glowBrush(Gdiplus::Color(80, dotColor.GetR(), dotColor.GetG(), dotColor.GetB()));
    g.FillEllipse(&glowBrush, dotX - ScaleF(2.0f, scale), dotY - ScaleF(2.0f, scale),
                  dotSize + ScaleF(4.0f, scale), dotSize + ScaleF(4.0f, scale));
    Gdiplus::SolidBrush dotBrush(dotColor);
    g.FillEllipse(&dotBrush, dotX, dotY, dotSize, dotSize);

    // Pill label text
    Gdiplus::SolidBrush txtBrush(textColor);
    Gdiplus::StringFormat fmt;
    fmt.SetAlignment(Gdiplus::StringAlignmentNear);
    fmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    Gdiplus::RectF txtRect(dotX + dotSize + dotGap - ScaleF(1.0f, scale), pillY, pillW - padH - dotSize - dotGap, pillH);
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
    // Restore persisted pin preference from RDR2_DLSSG_Reflex2.ini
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
    visibleUntilTick_.store(GetTickCount64() + durationMs);
    dirty_.store(true);
}

void OsdOverlay::TogglePinned() {
    const bool nowPinned = !pinned_.load();
    pinned_.store(nowPinned);
    ShowNotification(nowPinned ? "Przypieto panel" : "Auto-ukrywanie", 2400);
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

void OsdOverlay::RenderLiquidGlassToLayeredWindow(HWND hwnd, int x, int y, int width, int height, BYTE globalAlpha) {
    if (!hwnd || width <= 0 || height <= 0) {
        return;
    }

    HDC screenDC = GetDC(nullptr);
    HDC memDC = CreateCompatibleDC(screenDC);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height; // Top-down DIB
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
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        g.Clear(Gdiplus::Color(0, 0, 0, 0));

        const float s = uiScale_.load();
        const float shadowPad = ScaleF(static_cast<float>(kBaseShadowPad), s);
        const float cardX = shadowPad;
        const float cardY = shadowPad * 0.65f;
        const float cardW = static_cast<float>(width) - shadowPad * 2.0f;
        const float cardH = static_cast<float>(height) - shadowPad * 2.0f;
        const float radius = ScaleF(22.0f, s);

        // 1. Soft multi-pass ambient drop shadow (floating glass depth)
        for (int i = 4; i >= 1; --i) {
            const float spread = ScaleF(static_cast<float>(i) * 2.4f, s);
            const float yOff = ScaleF(static_cast<float>(i) * 1.4f, s);
            Gdiplus::GraphicsPath shadowPath;
            AddRoundedRect(shadowPath, cardX - spread * 0.5f, cardY + yOff, cardW + spread, cardH + spread * 0.35f, radius + spread * 0.4f);
            const BYTE alpha = static_cast<BYTE>(28 - i * 5);
            Gdiplus::SolidBrush sb(Gdiplus::Color(alpha, 4, 8, 16));
            g.FillPath(&sb, &shadowPath);
        }

        // 2. Main Apple Liquid Glass card shape
        Gdiplus::GraphicsPath cardPath;
        AddRoundedRect(cardPath, cardX, cardY, cardW, cardH, radius);

        // Translucent frosted obsidian/glass gradient body
        Gdiplus::LinearGradientBrush bodyBrush(
            Gdiplus::PointF(cardX, cardY),
            Gdiplus::PointF(cardX, cardY + cardH),
            Gdiplus::Color(178, 32, 39, 54),
            Gdiplus::Color(204, 15, 19, 28));
        g.FillPath(&bodyBrush, &cardPath);

        // 3. Liquid Glass specular refraction layers (clipped to card)
        Gdiplus::GraphicsState clipState = g.Save();
        g.SetClip(&cardPath);

        // Upper liquid-glass sheen
        Gdiplus::LinearGradientBrush topSheen(
            Gdiplus::PointF(cardX, cardY),
            Gdiplus::PointF(cardX, cardY + cardH * 0.46f),
            Gdiplus::Color(58, 255, 255, 255),
            Gdiplus::Color(0, 255, 255, 255));
        g.FillRectangle(&topSheen, cardX, cardY, cardW, cardH * 0.46f);

        // Subtle cool-blue ambient refraction glow near bottom-right rim
        Gdiplus::LinearGradientBrush bottomTint(
            Gdiplus::PointF(cardX, cardY + cardH * 0.65f),
            Gdiplus::PointF(cardX + cardW, cardY + cardH),
            Gdiplus::Color(0, 96, 165, 250),
            Gdiplus::Color(32, 125, 211, 252));
        g.FillRectangle(&bottomTint, cardX, cardY + cardH * 0.65f, cardW, cardH * 0.35f);

        // Inner micro-refraction rim (1px inset)
        Gdiplus::GraphicsPath innerRimPath;
        const float inset = std::max(1.2f, ScaleF(1.4f, s));
        AddRoundedRect(innerRimPath, cardX + inset, cardY + inset, cardW - inset * 2.0f, cardH - inset * 2.0f, std::max(4.0f, radius - inset));
        Gdiplus::Pen innerRimPen(Gdiplus::Color(34, 255, 255, 255), std::max(1.0f, ScaleF(1.0f, s)));
        g.DrawPath(&innerRimPen, &innerRimPath);

        g.Restore(clipState);

        // 4. Crisp luminous outer Liquid Glass border (bright specular top -> soft icy bottom)
        Gdiplus::LinearGradientBrush rimGrad(
            Gdiplus::PointF(cardX, cardY),
            Gdiplus::PointF(cardX, cardY + cardH),
            Gdiplus::Color(168, 255, 255, 255),
            Gdiplus::Color(62, 186, 218, 255));
        Gdiplus::Pen outerBorder(&rimGrad, std::max(1.2f, ScaleF(1.35f, s)));
        g.DrawPath(&outerBorder, &cardPath);

        // 5. Typography setup (Segoe UI Variable / Segoe UI)
        Gdiplus::FontFamily fontFamily(L"Segoe UI");
        Gdiplus::Font fontTitle(&fontFamily, ScaleF(13.0f, s), Gdiplus::FontStyleBold, Gdiplus::UnitPoint);
        Gdiplus::Font fontToast(&fontFamily, ScaleF(10.5f, s), Gdiplus::FontStyleRegular, Gdiplus::UnitPoint);
        Gdiplus::Font fontLabel(&fontFamily, ScaleF(11.5f, s), Gdiplus::FontStyleRegular, Gdiplus::UnitPoint);
        Gdiplus::Font fontPill(&fontFamily, ScaleF(10.2f, s), Gdiplus::FontStyleBold, Gdiplus::UnitPoint);
        Gdiplus::Font fontFoot(&fontFamily, ScaleF(8.6f, s), Gdiplus::FontStyleRegular, Gdiplus::UnitPoint);

        const ModConfig cfg = ConfigManager::Instance().GetSnapshot();
        const StreamlineRuntimeStatus slStatus = StreamlineBridge::Instance().GetStatus();
        const bool ngxCaptured = NGXInterceptor::Instance().HasCapturedFrames();

        std::string bannerMsg;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            bannerMsg = lastBannerText_;
        }

        const float padX = ScaleF(18.0f, s);
        const float leftX = cardX + padX;
        const float rightX = cardX + cardW - padX;

        // Header row: Brand title left, subtle action toast right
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

        Gdiplus::SolidBrush titleBrush(Gdiplus::Color(246, 245, 249, 255));
        Gdiplus::RectF rcTitle(leftX, cardY + ScaleF(11.0f, s), cardW * 0.56f, ScaleF(24.0f, s));
        g.DrawString(L"RDR2  DLSS-G", -1, &fontTitle, rcTitle, &fmtLeft, &titleBrush);

        if (!bannerMsg.empty()) {
            Gdiplus::SolidBrush toastBrush(Gdiplus::Color(195, 198, 224, 255));
            std::wstring wToast = Utf8ToWide(bannerMsg);
            Gdiplus::RectF rcToast(cardX + cardW * 0.42f, cardY + ScaleF(11.0f, s), cardW * 0.58f - padX, ScaleF(24.0f, s));
            g.DrawString(wToast.c_str(), -1, &fontToast, rcToast, &fmtRight, &toastBrush);
        }

        // Subtle glass hairline divider
        const float divY = cardY + ScaleF(40.0f, s);
        Gdiplus::LinearGradientBrush divGrad(
            Gdiplus::PointF(leftX, divY),
            Gdiplus::PointF(rightX, divY),
            Gdiplus::Color(10, 255, 255, 255),
            Gdiplus::Color(42, 255, 255, 255));
        Gdiplus::Pen divPen(&divGrad, std::max(1.0f, ScaleF(1.0f, s)));
        g.DrawLine(&divPen, leftX, divY, rightX, divY);

        Gdiplus::SolidBrush labelBrush(Gdiplus::Color(222, 218, 228, 242));

        // Row 1: DLSS Frame Generation
        const float row1Y = cardY + ScaleF(59.0f, s);
        Gdiplus::RectF rcLbl1(leftX, row1Y - ScaleF(12.0f, s), ScaleF(170.0f, s), ScaleF(24.0f, s));
        g.DrawString(L"Frame Generation", -1, &fontLabel, rcLbl1, &fmtLeft, &labelBrush);

        if (cfg.dlssgMode == DLSSGModeSetting::Off) {
            DrawGlassPill(
                g, fontPill, L"OFF", rightX, row1Y, s,
                Gdiplus::Color(68, 244, 63, 94), Gdiplus::Color(44, 190, 18, 60),
                Gdiplus::Color(145, 253, 164, 175), Gdiplus::Color(255, 251, 113, 133),
                Gdiplus::Color(250, 255, 232, 236));
        } else if (!slStatus.dlssgSupported) {
            DrawGlassPill(
                g, fontPill, L"UNSUPPORTED", rightX, row1Y, s,
                Gdiplus::Color(70, 245, 158, 11), Gdiplus::Color(44, 180, 83, 9),
                Gdiplus::Color(145, 253, 224, 71), Gdiplus::Color(255, 251, 191, 36),
                Gdiplus::Color(250, 255, 247, 220));
        } else {
            wchar_t pillBuf[48]{};
            if (cfg.dlssgMode == DLSSGModeSetting::Dynamic) {
                swprintf_s(pillBuf, L"ON  Dynamic");
            } else {
                swprintf_s(pillBuf, L"ON  %u\u00D7", cfg.numFramesToGenerate + 1u);
            }
            if (slStatus.dlssgCurrentlyActive) {
                DrawGlassPill(
                    g, fontPill, pillBuf, rightX, row1Y, s,
                    Gdiplus::Color(76, 16, 185, 129), Gdiplus::Color(48, 5, 150, 105),
                    Gdiplus::Color(165, 110, 231, 183), Gdiplus::Color(255, 74, 222, 128),
                    Gdiplus::Color(252, 236, 253, 245));
            } else {
                std::wstring waitTxt = ngxCaptured ? (std::wstring(pillBuf) + L"  Standby") : L"Czeka na DLSS";
                DrawGlassPill(
                    g, fontPill, waitTxt, rightX, row1Y, s,
                    Gdiplus::Color(68, 245, 158, 11), Gdiplus::Color(44, 217, 119, 6),
                    Gdiplus::Color(145, 252, 211, 77), Gdiplus::Color(255, 250, 204, 21),
                    Gdiplus::Color(250, 255, 248, 220));
            }
        }

        // Row 2: NVIDIA Reflex / Reflex 2
        const float row2Y = cardY + ScaleF(91.0f, s);
        Gdiplus::RectF rcLbl2(leftX, row2Y - ScaleF(12.0f, s), ScaleF(170.0f, s), ScaleF(24.0f, s));
        g.DrawString(L"NVIDIA Reflex", -1, &fontLabel, rcLbl2, &fmtLeft, &labelBrush);

        switch (cfg.reflexMode) {
            case ReflexModeSetting::Off: {
                std::wstring txt = slStatus.dlssgCurrentlyActive ? L"Auto (FG)" : L"OFF";
                DrawGlassPill(
                    g, fontPill, txt, rightX, row2Y, s,
                    Gdiplus::Color(58, 148, 163, 184), Gdiplus::Color(36, 100, 116, 139),
                    Gdiplus::Color(120, 203, 213, 225), Gdiplus::Color(235, 148, 163, 184),
                    Gdiplus::Color(240, 226, 232, 240));
                break;
            }
            case ReflexModeSetting::LowLatency:
                DrawGlassPill(
                    g, fontPill, L"Reflex 1", rightX, row2Y, s,
                    Gdiplus::Color(70, 20, 184, 166), Gdiplus::Color(46, 13, 148, 136),
                    Gdiplus::Color(155, 94, 234, 212), Gdiplus::Color(255, 45, 212, 191),
                    Gdiplus::Color(252, 240, 253, 250));
                break;
            case ReflexModeSetting::LowLatencyWithBoost:
                DrawGlassPill(
                    g, fontPill, L"Reflex 1 + Boost", rightX, row2Y, s,
                    Gdiplus::Color(76, 16, 185, 129), Gdiplus::Color(48, 5, 150, 105),
                    Gdiplus::Color(165, 110, 231, 183), Gdiplus::Color(255, 74, 222, 128),
                    Gdiplus::Color(252, 236, 253, 245));
                break;
            case ReflexModeSetting::Reflex2FrameWarp:
                if (slStatus.latewarpCurrentlyActive) {
                    DrawGlassPill(
                        g, fontPill, L"Reflex 2 Warp", rightX, row2Y, s,
                        Gdiplus::Color(86, 14, 165, 233), Gdiplus::Color(54, 2, 132, 199),
                        Gdiplus::Color(180, 125, 211, 252), Gdiplus::Color(255, 56, 189, 248),
                        Gdiplus::Color(252, 240, 249, 255));
                } else {
                    std::wstring txt = slStatus.latewarpSupported ? L"Reflex 2 (Standby)" : L"R1 + Boost (brak R2)";
                    DrawGlassPill(
                        g, fontPill, txt, rightX, row2Y, s,
                        Gdiplus::Color(68, 56, 189, 248), Gdiplus::Color(42, 3, 105, 161),
                        Gdiplus::Color(138, 125, 211, 252), Gdiplus::Color(255, 125, 211, 252),
                        Gdiplus::Color(246, 224, 242, 254));
                }
                break;
        }

        // Subtle Footer Hints
        Gdiplus::SolidBrush footBrush(Gdiplus::Color(152, 210, 222, 238));
        const wchar_t* footer = pinned_.load()
                                    ? L"F8 Ukryj  \u2022  F9 FG  \u2022  F10 2\u00D7\u20136\u00D7  \u2022  F11 Reflex  \u2022  F12 Reload"
                                    : L"F8 Przypnij  \u2022  F9 FG  \u2022  F10 2\u00D7\u20136\u00D7  \u2022  F11 Reflex  \u2022  F12 Reload";
        Gdiplus::RectF rcFoot(leftX, cardY + ScaleF(110.0f, s), cardW - padX * 2.0f, ScaleF(18.0f, s));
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
    const bool gdipOk = (Gdiplus::GdiplusStartup(&gdipToken, &gdipInput, nullptr) == Gdiplus::Ok);
    if (!gdipOk) {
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
        L"RDR2_LiquidGlass_OSD",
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
        LOG_WARN("Failed to create Liquid Glass OSD window (error=%lu).", GetLastError());
        Gdiplus::GdiplusShutdown(gdipToken);
        running_.store(false);
        return;
    }

    LOG_INFO("Liquid Glass OSD initialized (top-right, auto-scaled, F8 to pin/unpin).");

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

        // Smooth Apple-style fade-in (180ms) and fade-out (280ms)
        const float prevAlpha = currentAlpha;
        if (wantVisible) {
            currentAlpha = std::min(1.0f, currentAlpha + dtSec / 0.18f);
        } else {
            currentAlpha = std::max(0.0f, currentAlpha - dtSec / 0.28f);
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
            const int y = topEdge + margin - static_cast<int>(shadowPad * 0.65f);

            const bool sizeChanged = (curW != lastW || curH != lastH);
            const bool needRedraw = !windowShown || sizeChanged || alphaAnimating ||
                                    dirty_.exchange(false) || (now - lastContentPaint) >= 250;

            if (needRedraw) {
                const BYTE alphaByte = static_cast<BYTE>(std::clamp(std::lround(currentAlpha * 255.0f), 0L, 255L));
                RenderLiquidGlassToLayeredWindow(overlayHwnd_, x, y, curW, curH, alphaByte);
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
            // Fully hide window once faded out so DWM DirectFlip (iFlip=1) is completely undisturbed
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
