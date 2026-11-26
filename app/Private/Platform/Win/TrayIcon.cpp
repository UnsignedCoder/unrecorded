#include "app/Public/Platform/Win/TrayIcon.h"

#include <algorithm>

#include <windows.h>
#include <shellapi.h>

#include "app/Public/Platform/Win/MessageWindow.h"
#include "engine/Public/Core/LogCategories.h"

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")

namespace unsignedhx {

namespace {
    /** The icon's callback message. */
    constexpr UINT TrayCallback = WM_APP + 1;
    /** Our one icon's id. */
    constexpr UINT TrayId = 1;

    /** Copies Text into a fixed WCHAR buffer, truncating. */
    template <std::size_t N>
    void CopyTruncated(WCHAR (&Out)[N], const std::wstring& Text) {
        const std::size_t Count = std::min(Text.size(), N - 1);
        Text.copy(Out, Count);
        Out[Count] = L'\0';
    }

    NOTIFYICONDATAW BaseData(HWND Hwnd) {
        NOTIFYICONDATAW Data{};
        Data.cbSize = sizeof(Data);
        Data.hWnd = Hwnd;
        Data.uID = TrayId;
        return Data;
    }
} // namespace

TrayIcon::TrayIcon(void* Icon, const std::wstring& Tooltip, Callbacks InCallbacks)
    : Handlers(std::move(InCallbacks)), IconHandle(Icon), TooltipText(Tooltip) {
    TaskbarCreatedMessage = RegisterWindowMessageW(L"TaskbarCreated");
    Window = std::make_unique<MessageWindow>([this](void* Hwnd, std::uint32_t Message, std::uintptr_t WParam, std::intptr_t LParam, std::intptr_t& OutResult) {
        return OnMessage(Hwnd, Message, WParam, LParam, OutResult);
    });
    Add();
}

TrayIcon::~TrayIcon() {
    if (bAdded && Window && Window->GetHandle()) {
        NOTIFYICONDATAW Data = BaseData(static_cast<HWND>(Window->GetHandle()));
        Shell_NotifyIconW(NIM_DELETE, &Data);
    }
}

void TrayIcon::Add() {
    if (!Window || !Window->GetHandle()) {
        return;
    }
    NOTIFYICONDATAW Data = BaseData(static_cast<HWND>(Window->GetHandle()));
    Data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    Data.uCallbackMessage = TrayCallback;
    Data.hIcon = static_cast<HICON>(IconHandle);
    CopyTruncated(Data.szTip, TooltipText);
    Shell_NotifyIconW(NIM_DELETE, &Data); // after an Explorer restart the old entry may linger
    bAdded = Shell_NotifyIconW(NIM_ADD, &Data) != FALSE;
    if (!bAdded) {
        YTM_LOG(LogPlatform, Warning, "Couldn't add the tray icon");
        return;
    }
    Data.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &Data);
}

void TrayIcon::SetTooltip(const std::wstring& Tooltip) {
    if (Tooltip == TooltipText) {
        return;
    }
    TooltipText = Tooltip;
    if (!bAdded) {
        return;
    }
    NOTIFYICONDATAW Data = BaseData(static_cast<HWND>(Window->GetHandle()));
    Data.uFlags = NIF_TIP | NIF_SHOWTIP;
    CopyTruncated(Data.szTip, TooltipText);
    Shell_NotifyIconW(NIM_MODIFY, &Data);
}

void TrayIcon::ShowMessage(const std::wstring& Title, const std::wstring& Text) {
    if (!bAdded) {
        return;
    }
    NOTIFYICONDATAW Data = BaseData(static_cast<HWND>(Window->GetHandle()));
    Data.uFlags = NIF_INFO;
    Data.dwInfoFlags = NIIF_NONE | NIIF_NOSOUND | NIIF_RESPECT_QUIET_TIME;
    CopyTruncated(Data.szInfoTitle, Title);
    CopyTruncated(Data.szInfo, Text.empty() ? std::wstring(L" ") : Text);
    Shell_NotifyIconW(NIM_MODIFY, &Data);
}

void TrayIcon::ShowMenu() {
    if (!Handlers.BuildMenu) {
        return;
    }
    const HWND Hwnd = static_cast<HWND>(Window->GetHandle());
    HMENU Menu = CreatePopupMenu();
    if (!Menu) {
        return;
    }
    for (const MenuItem& Item : Handlers.BuildMenu()) {
        if (Item.Id == 0) {
            AppendMenuW(Menu, MF_SEPARATOR, 0, nullptr);
            continue;
        }
        AppendMenuW(Menu, MF_STRING | (Item.bDisabled ? MF_GRAYED : 0), Item.Id, Item.Text.c_str());
        if (Item.bDefault) {
            SetMenuDefaultItem(Menu, Item.Id, FALSE);
        }
    }
    POINT Cursor{};
    GetCursorPos(&Cursor);
    // Documented quirk: without SetForegroundWindow the menu doesn't close when clicking elsewhere.
    SetForegroundWindow(Hwnd);
    const UINT Flags = TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | (GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN);
    const auto Picked = static_cast<std::uint32_t>(TrackPopupMenuEx(Menu, Flags, Cursor.x, Cursor.y, Hwnd, nullptr));
    PostMessageW(Hwnd, WM_NULL, 0, 0);
    DestroyMenu(Menu);
    if (Picked != 0 && Handlers.Command) {
        Handlers.Command(Picked);
    }
}

bool TrayIcon::OnMessage(void* Hwnd, const std::uint32_t Message, const std::uintptr_t WParam, const std::intptr_t LParam, std::intptr_t& OutResult) {
    (void)Hwnd;
    (void)WParam;
    if (TaskbarCreatedMessage != 0 && Message == TaskbarCreatedMessage) {
        Add();
        OutResult = 0;
        return true;
    }
    if (Message != TrayCallback) {
        return false;
    }
    // NOTIFYICON_VERSION_4: the event is LOWORD(lParam).
    switch (LOWORD(LParam)) {
        case NIN_SELECT:
        case NIN_KEYSELECT:
            if (Handlers.Activated) {
                Handlers.Activated();
            }
            break;
        case WM_CONTEXTMENU:
            ShowMenu();
            break;
        default:
            break;
    }
    OutResult = 0;
    return true;
}

} // namespace unsignedhx
