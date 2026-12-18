#include "WindowPickOutline.h"
#include "AppTheme.h"

#include <dwmapi.h>
#include <QPalette>
#include <QPainterPath>
#include <QRegion>

namespace {
QRegion frameShape(const QRect& rect, int radius) {
    if (rect.isEmpty()) return {};
    if (radius == 0) return QRegion(rect);
    QPainterPath path;
    path.addRoundedRect(QRectF(rect), radius, radius);
    return QRegion(path.toFillPolygon().toPolygon());
}

bool placeAtFrame(HWND outline, const RECT& frame, HWND target, bool followTargetStack) {
    RECT current{};
    const bool inPlace = ::GetWindowRect(outline, &current) && ::EqualRect(&current, &frame);
    HWND above = followTargetStack ? ::GetWindow(target, GW_HWNDPREV) : nullptr;
    if (inPlace && (!followTargetStack || above == outline)) return true;
    const UINT flags = SWP_NOACTIVATE | SWP_NOOWNERZORDER | (above == outline ? SWP_NOZORDER : 0);
    return ::SetWindowPos(outline, above && above != outline ? above : HWND_TOPMOST, frame.left, frame.top,
                          frame.right - frame.left, frame.bottom - frame.top,
                          flags) != FALSE;
}
}

WindowPickOutline::WindowPickOutline(QWidget* owner, int cornerRadiusDip)
    : QWidget(owner, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                     Qt::WindowTransparentForInput | Qt::WindowDoesNotAcceptFocus | Qt::NoDropShadowWindowHint),
      m_cornerRadiusDip(cornerRadiusDip) {
    setObjectName("captionTargetOutline");
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAppearance(app_theme::pickerOutline, m_widthHundredths);
    setAutoFillBackground(true);
}

void WindowPickOutline::setAppearance(const QColor& color, int widthHundredths) {
    m_widthHundredths = widthHundredths;
    if (palette().color(QPalette::Window) != color) {
        QPalette colors = palette();
        colors.setColor(QPalette::Window, color);
        setPalette(colors);
    }
}

void WindowPickOutline::showAround(HWND target, bool followTargetStack) {
    RECT frame{};
    DWORD cloaked = 0;
    if (!target || !::IsWindowVisible(target) || ::IsIconic(target) ||
        (SUCCEEDED(::DwmGetWindowAttribute(target, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) ||
        ((FAILED(::DwmGetWindowAttribute(target, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))) ||
          ::IsRectEmpty(&frame)) && !::GetWindowRect(target, &frame)) || ::IsRectEmpty(&frame)) {
        hide();
        return;
    }

    // Both the browser frame and the top-level overlay use native desktop pixels.
    const auto outline = reinterpret_cast<HWND>(winId());
    const QSize size(frame.right - frame.left, frame.bottom - frame.top);
    if (!placeAtFrame(outline, frame, target, followTargetStack) || !setFrameRegion(outline, size)) {
        hide();
        return;
    }
    if (!isVisible()) {
        show();
        // Showing a Qt tool window can restore its previous placement.
        if (!placeAtFrame(outline, frame, target, followTargetStack)) hide();
    }
}

bool WindowPickOutline::setFrameRegion(HWND outline, const QSize& size) {
    const UINT dpi = ::GetDpiForWindow(outline);
    const int border = qMax(1, ::MulDiv(m_widthHundredths, dpi, 100 * USER_DEFAULT_SCREEN_DPI));
    const int radius = qMin(::MulDiv(m_cornerRadiusDip, dpi, USER_DEFAULT_SCREEN_DPI),
                            qMin(size.width(), size.height()) / 2);
    if (isVisible() && size == m_regionSize && border == m_border && radius == m_radius) return true;

    // Shape the window in physical pixels. A fractional Qt scale must not round
    // a full-screen border onto the adjacent monitor or cover the target's interior.
    const QRect outer(QPoint(), size);
    const QRect inner = outer.adjusted(border, border, -border, -border);
    const QRegion ring = frameShape(outer, radius).subtracted(frameShape(inner, qMax(0, radius - border)));
    HRGN region = ring.toHRGN();
    if (!region) return false;
    if (!::SetWindowRgn(outline, region, TRUE)) {
        ::DeleteObject(region); // Windows takes ownership only on success.
        return false;
    }
    m_regionSize = size;
    m_border = border;
    m_radius = radius;
    return true;
}
