#include "app/Public/Shell/WindowChrome.h"

#include <QCoreApplication>
#include <QGuiApplication>

#ifdef Q_OS_WIN
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#pragma comment(lib, "dwmapi.lib")
#endif

namespace unsignedhx {

WindowChrome::WindowChrome(QObject* Parent) : QObject(Parent) {}

WindowChrome::~WindowChrome() {
    if (bInstalled) {
        QCoreApplication::instance()->removeNativeEventFilter(this);
    }
}

void WindowChrome::SetWindow(QQuickWindow* Value) {
    if (Window == Value) {
        return;
    }
    if (Window) {
        disconnect(Window, nullptr, this, nullptr);
    }
    Window = Value;
    emit windowChanged();
    if (Window) {
        connect(Window, &QWindow::windowStateChanged, this, &WindowChrome::maximizedChanged);
        Install();
    }
}

bool WindowChrome::IsWindowMaximized() const {
    return Window && (Window->windowStates() & Qt::WindowMaximized);
}

void WindowChrome::minimize() {
    if (Window) {
        Window->showMinimized();
    }
}

void WindowChrome::toggleMaximize() {
    if (!Window) {
        return;
    }
    if (IsWindowMaximized()) {
        Window->showNormal();
    } else {
        Window->showMaximized();
    }
}

void WindowChrome::close() {
    if (Window) {
        Window->close();
    }
}

bool WindowChrome::ItemContains(QQuickItem* Item, const QPointF ScenePoint) const {
    if (!Item || !Item->isVisible()) {
        return false;
    }
    return Item->contains(Item->mapFromScene(ScenePoint));
}

WindowChrome::Hit WindowChrome::HitTest(const QPointF Point, const bool bMaximised) const {
    // Full screen (full-screen lyrics) has no frame to resize and no title bar to drag.
    if (!Window || (Window->windowStates() & Qt::WindowFullScreen)) {
        return Hit::Client;
    }
    const qreal W = Window->width();
    const qreal H = Window->height();
    if (!bMaximised) {
        const bool L = Point.x() < BorderWidth;
        const bool R = Point.x() >= W - BorderWidth;
        const bool T = Point.y() < BorderWidth;
        const bool B = Point.y() >= H - BorderWidth;
        if (T && L) return Hit::TopLeft;
        if (T && R) return Hit::TopRight;
        if (B && L) return Hit::BottomLeft;
        if (B && R) return Hit::BottomRight;
        if (L) return Hit::Left;
        if (R) return Hit::Right;
        if (T) return Hit::Top;
        if (B) return Hit::Bottom;
    }
    if (ItemContains(MaximizeButton, Point)) {
        return Hit::MaxButton;
    }
    if (TitleBar && ItemContains(TitleBar, Point)) {
        for (QQuickItem* Interactive : InteractiveItems) {
            if (ItemContains(Interactive, Point)) {
                return Hit::Client;
            }
        }
        return Hit::Caption;
    }
    return Hit::Client;
}

void WindowChrome::SetMaximizeState(const bool bHovered, const bool bPressed) {
    if (bHovered == bMaximizeHovered && bPressed == bMaximizePressed) {
        return;
    }
    bMaximizeHovered = bHovered;
    bMaximizePressed = bPressed;
    emit maximizeStateChanged();
}

void WindowChrome::Install() {
#ifdef Q_OS_WIN
    if (!Window) {
        return;
    }
    // Frameless to Qt (no Qt frame margins), but native caption/resize styles for Windows.
    Window->setFlag(Qt::FramelessWindowHint, true);
    const HWND Hwnd = reinterpret_cast<HWND>(Window->winId());
    NativeHandle = reinterpret_cast<quintptr>(Hwnd);
    // When Qt tears the native window down, stop handling its messages.
    connect(Window, &QObject::destroyed, this, [this] { NativeHandle = 0; });
    connect(Window, &QWindow::visibleChanged, this, [this](bool bVisible) {
        if (!bVisible && Window && !Window->handle()) {
            NativeHandle = 0;
        }
    });
    LONG_PTR Style = GetWindowLongPtrW(Hwnd, GWL_STYLE);
    Style |= WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZEBOX | WS_MINIMIZEBOX | WS_SYSMENU;
    Style &= ~WS_POPUP;
    SetWindowLongPtrW(Hwnd, GWL_STYLE, Style);
    // A 1 px top margin keeps the DWM shadow and Windows 11 rounded corners.
    const MARGINS Margins{0, 0, 1, 0};
    DwmExtendFrameIntoClientArea(Hwnd, &Margins);
    SetWindowPos(Hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (!bInstalled) {
        QCoreApplication::instance()->installNativeEventFilter(this);
        bInstalled = true;
    }
#endif
}

bool WindowChrome::nativeEventFilter(const QByteArray& EventType, void* Message, qintptr* Result) {
#ifdef Q_OS_WIN
    if (EventType != "windows_generic_MSG" || !Window || NativeHandle == 0) {
        return false;
    }
    MSG* Msg = static_cast<MSG*>(Message);
    if (reinterpret_cast<quintptr>(Msg->hwnd) != NativeHandle) {
        return false;
    }
    // Qt calls native filters twice for queued messages: from the window procedure (with a
    // result) and first from QEventDispatcherWin32::processEvents with Result == nullptr.
    // WM_NCMOUSEMOVE / WM_NCLBUTTON* over the maximise button are queued, so writing *Result
    // there was an access violation (crash-20261126-155527: hovering the maximise button).
    qintptr Ignored = 0;
    qintptr* Out = Result ? Result : &Ignored;
    if (Msg->message == WM_NCDESTROY) {
        NativeHandle = 0; // the HWND is gone; any later message is for someone else
        return false;
    }
    switch (Msg->message) {
        case WM_NCCALCSIZE: {
            if (Msg->wParam != TRUE) {
                return false;
            }
            // Client area = whole window (no system title bar). Maximised windows extend past the
            // monitor by the frame size, so pull the edges back in or content gets clipped.
            if (IsZoomed(Msg->hwnd)) {
                auto* Params = reinterpret_cast<NCCALCSIZE_PARAMS*>(Msg->lParam);
                const UINT Dpi = GetDpiForWindow(Msg->hwnd);
                const int Frame = GetSystemMetricsForDpi(SM_CXFRAME, Dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, Dpi);
                const int FrameY = GetSystemMetricsForDpi(SM_CYFRAME, Dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, Dpi);
                Params->rgrc[0].left += Frame;
                Params->rgrc[0].right -= Frame;
                Params->rgrc[0].top += FrameY;
                Params->rgrc[0].bottom -= FrameY;
            }
            *Out = 0;
            return true;
        }
        case WM_NCHITTEST: {
            POINT Cursor{GET_X_LPARAM(Msg->lParam), GET_Y_LPARAM(Msg->lParam)};
            ScreenToClient(Msg->hwnd, &Cursor);
            const qreal Scale = Window->devicePixelRatio();
            const Hit H = HitTest(QPointF(Cursor.x / Scale, Cursor.y / Scale), IsZoomed(Msg->hwnd) != FALSE);
            static constexpr LRESULT Codes[] = {HTCLIENT, HTCAPTION, HTMAXBUTTON, HTLEFT,   HTRIGHT,      HTTOP,
                                                HTBOTTOM, HTTOPLEFT, HTTOPRIGHT,  HTBOTTOMLEFT, HTBOTTOMRIGHT};
            *Out = Codes[static_cast<int>(H)];
            if (H != Hit::MaxButton) {
                SetMaximizeState(false, false);
            }
            return true;
        }
        // The maximise button is non-client (for Snap Layouts), so QML never sees its mouse:
        // drive its hover/press state and the click from here.
        case WM_NCMOUSEMOVE:
            if (Msg->wParam == HTMAXBUTTON) {
                if (!bMaximizeHovered) {
                    TRACKMOUSEEVENT Track{sizeof(TRACKMOUSEEVENT), TME_LEAVE | TME_NONCLIENT, Msg->hwnd, 0};
                    TrackMouseEvent(&Track);
                }
                SetMaximizeState(true, bMaximizePressed);
                *Out = 0;
                return true;
            }
            SetMaximizeState(false, false);
            return false;
        case WM_NCMOUSELEAVE:
            SetMaximizeState(false, false);
            return false;
        case WM_NCLBUTTONDOWN:
            if (Msg->wParam == HTMAXBUTTON) {
                SetMaximizeState(true, true);
                *Out = 0;
                return true;
            }
            return false;
        case WM_NCLBUTTONUP:
            if (Msg->wParam == HTMAXBUTTON) {
                const bool bWasPressed = bMaximizePressed;
                SetMaximizeState(true, false);
                if (bWasPressed) {
                    toggleMaximize();
                }
                *Out = 0;
                return true;
            }
            return false;
        default:
            return false;
    }
#else
    (void)EventType;
    (void)Message;
    (void)Result;
    return false;
#endif
}

} // namespace unsignedhx
