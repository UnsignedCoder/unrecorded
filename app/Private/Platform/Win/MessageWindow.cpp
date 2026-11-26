#include "app/Public/Platform/Win/MessageWindow.h"

#include <windows.h>

#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    constexpr wchar_t ClassName[] = L"Unrecorded.MessageWindow";

    LRESULT CALLBACK WindowProc(HWND Hwnd, UINT Message, WPARAM WParam, LPARAM LParam) {
        if (Message == WM_NCCREATE) {
            const auto* Create = reinterpret_cast<const CREATESTRUCTW*>(LParam);
            SetWindowLongPtrW(Hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(Create->lpCreateParams));
        }
        const auto* Self = reinterpret_cast<const MessageWindow*>(GetWindowLongPtrW(Hwnd, GWLP_USERDATA));
        if (Self) {
            std::intptr_t Result = 0;
            if (Self->Handle(Hwnd, Message, WParam, LParam, Result)) {
                return Result;
            }
        }
        return DefWindowProcW(Hwnd, Message, WParam, LParam);
    }

    /** Registers the window class once per process. */
    bool EnsureClass() {
        static const bool bRegistered = [] {
            WNDCLASSEXW Class{};
            Class.cbSize = sizeof(Class);
            Class.lpfnWndProc = &WindowProc;
            Class.hInstance = GetModuleHandleW(nullptr);
            Class.lpszClassName = ClassName;
            return RegisterClassExW(&Class) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
        }();
        return bRegistered;
    }
} // namespace

MessageWindow::MessageWindow(Handler InHandler) : OnMessage(std::move(InHandler)) {
    if (!EnsureClass()) {
        YTM_LOG(LogPlatform, Error, "Couldn't register the message window class ({})", GetLastError());
        return;
    }
    Hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, ClassName, L"Unrecorded", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), this);
    if (!Hwnd) {
        YTM_LOG(LogPlatform, Error, "Couldn't create the message window ({})", GetLastError());
    }
}

MessageWindow::~MessageWindow() {
    if (Hwnd) {
        SetWindowLongPtrW(static_cast<HWND>(Hwnd), GWLP_USERDATA, 0); // no handler calls during teardown
        DestroyWindow(static_cast<HWND>(Hwnd));
    }
}

} // namespace unsignedhx
