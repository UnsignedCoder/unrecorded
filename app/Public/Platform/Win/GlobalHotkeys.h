#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>

namespace unsignedhx {
    class MessageWindow;

    /**
     * @brief System-wide shortcuts through RegisterHotKey (plan 9.2).
     *
     * Each binding has a small integer id. Register() returns false when Windows refuses the
     * chord, which almost always means another program already owns it
     * (ERROR_HOTKEY_ALREADY_REGISTERED); the settings page shows that as a conflict.
     * MOD_NOREPEAT is always added, so holding the keys fires once.
     *
     * Media keys are not registered here: SMTC already delivers them (9.1).
     *
     * @note GUI thread only; Pressed runs on the GUI thread.
     */
    class GlobalHotkeys {
    public:
        /** @param InPressed Called with the id of the hotkey that fired. */
        explicit GlobalHotkeys(std::function<void(int)> InPressed);
        ~GlobalHotkeys();
        GlobalHotkeys(const GlobalHotkeys&) = delete;
        GlobalHotkeys& operator=(const GlobalHotkeys&) = delete;

        /**
         * @brief Registers (or re-registers) a hotkey.
         * @param Id The binding (1..0xBFFF).
         * @param Modifiers MOD_* bits (HotkeyChord::Modifiers).
         * @param VirtualKey VK_* code.
         * @param OutError The Win32 error when it fails (1409 = already registered elsewhere).
         * @return False if Windows refused it.
         */
        bool Register(int Id, std::uint32_t Modifiers, std::uint32_t VirtualKey, std::uint32_t& OutError);
        /** @brief Removes one hotkey (no-op if not registered). */
        void Unregister(int Id);
        /** @brief Removes every hotkey. */
        void UnregisterAll();

    private:
        /** The hotkey callback. */
        std::function<void(int)> Pressed;
        /** Receives WM_HOTKEY. */
        std::unique_ptr<MessageWindow> Window;
        /** Registered ids → (modifiers, vk), to skip no-op re-registrations. */
        std::map<int, std::pair<std::uint32_t, std::uint32_t>> Active;
    };
} // namespace unsignedhx
