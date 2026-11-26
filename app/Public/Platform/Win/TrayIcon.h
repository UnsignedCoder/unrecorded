#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace unsignedhx {
    class MessageWindow;

    /**
     * @brief The notification-area icon: tooltip, menu, click to show/hide, and balloon
     *        notifications (plan 9.3, 9.6).
     *
     * Plain Shell_NotifyIcon (NOTIFYICON_VERSION_4) rather than QSystemTrayIcon, which lives in
     * Qt Widgets and needs a QApplication: that would add Qt6Widgets.dll (and a widget style) to
     * an app that has no widgets, for about 200 lines of Win32 (ADR-0047). The menu is a native
     * popup menu; balloons (NIF_INFO) are shown by Windows as toast notifications without the
     * AppUserModelID + Start-menu shortcut a WinRT toast needs.
     *
     * The icon is re-added when Explorer restarts ("TaskbarCreated").
     *
     * @note GUI thread only. Callbacks run on the GUI thread (from the window procedure).
     */
    class TrayIcon {
    public:
        /** One menu row. Id 0 = separator. */
        struct MenuItem {
            /** Command id returned to OnCommand (non-zero). */
            std::uint32_t Id = 0;
            /** Label (UTF-16). */
            std::wstring Text;
            /** Greyed out. */
            bool bDisabled = false;
            /** Shown in bold (the default action: what a click on the icon does). */
            bool bDefault = false;
        };

        /** Event handlers. */
        struct Callbacks {
            /** Left click (or keyboard select) on the icon. */
            std::function<void()> Activated;
            /** Builds the menu at the moment it opens (labels follow the current state). */
            std::function<std::vector<MenuItem>()> BuildMenu;
            /** A menu command was picked. */
            std::function<void(std::uint32_t)> Command;
        };

        /**
         * @param Icon HICON for the notification area (owned by the caller, must outlive this).
         * @param Tooltip Initial tooltip.
         * @param InCallbacks Handlers.
         */
        TrayIcon(void* Icon, const std::wstring& Tooltip, Callbacks InCallbacks);
        ~TrayIcon();
        TrayIcon(const TrayIcon&) = delete;
        TrayIcon& operator=(const TrayIcon&) = delete;

        /** @brief True if the icon is in the notification area. */
        bool IsVisible() const { return bAdded; }
        /** @brief Changes the tooltip (truncated to 127 characters). */
        void SetTooltip(const std::wstring& Tooltip);
        /**
         * @brief Shows a notification (a toast on Windows 10/11). Respects quiet hours / focus assist.
         * @param Title First line (at most 63 characters).
         * @param Text Body (at most 255 characters).
         */
        void ShowMessage(const std::wstring& Title, const std::wstring& Text);

    private:
        /** Adds (or re-adds) the icon. */
        void Add();
        /** Shows the menu at the cursor and runs the picked command. */
        void ShowMenu();
        /** Handles the hidden window's messages. */
        bool OnMessage(void* Hwnd, std::uint32_t Message, std::uintptr_t WParam, std::intptr_t LParam, std::intptr_t& OutResult);

        /** Event handlers. */
        Callbacks Handlers;
        /** The window that receives the icon's callbacks. */
        std::unique_ptr<MessageWindow> Window;
        /** The icon (HICON, not owned). */
        void* IconHandle = nullptr;
        /** Current tooltip. */
        std::wstring TooltipText;
        /** "TaskbarCreated" message id. */
        std::uint32_t TaskbarCreatedMessage = 0;
        /** The icon was added. */
        bool bAdded = false;
    };
} // namespace unsignedhx
