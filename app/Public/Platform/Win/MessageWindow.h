#pragma once
#include <cstdint>
#include <functional>

namespace unsignedhx {
    /**
     * @brief A hidden Win32 window that receives the tray icon's callbacks and WM_HOTKEY
     *        (plan 9.2, 9.3).
     *
     * A plain hidden top-level window rather than a message-only one, because the shell's
     * "TaskbarCreated" broadcast (Explorer restarted: re-add the tray icon) never reaches
     * message-only windows. It is never shown and has WS_EX_TOOLWINDOW, so it has no taskbar
     * button. Messages arrive through the GUI thread's normal dispatch (Qt's event loop calls
     * DispatchMessage for every window of the thread), so the handler runs on the GUI thread.
     *
     * @note Create and destroy it on the GUI thread.
     */
    class MessageWindow {
    public:
        /**
         * Handler for one message. Return true if handled (OutResult is returned to Windows).
         * Parameters are the raw message values (HWND as void*).
         */
        using Handler = std::function<bool(void* Hwnd, std::uint32_t Message, std::uintptr_t WParam, std::intptr_t LParam, std::intptr_t& OutResult)>;

        /** @param InHandler Called for every message the window receives. */
        explicit MessageWindow(Handler InHandler);
        ~MessageWindow();
        MessageWindow(const MessageWindow&) = delete;
        MessageWindow& operator=(const MessageWindow&) = delete;

        /** @brief The HWND, or null if creation failed (logged). */
        void* GetHandle() const { return Hwnd; }

        /** @brief Runs the handler (called by the window procedure; not for other callers). */
        bool Handle(void* Window, std::uint32_t Message, std::uintptr_t WParam, std::intptr_t LParam, std::intptr_t& OutResult) const {
            return OnMessage && OnMessage(Window, Message, WParam, LParam, OutResult);
        }

    private:
        /** Called for every message. */
        Handler OnMessage;
        /** Our window. */
        void* Hwnd = nullptr;
    };
} // namespace unsignedhx
