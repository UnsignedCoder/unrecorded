#pragma once
#include <cstdint>

#include <QString>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief A global shortcut ("Ctrl+Alt+P") as text and as RegisterHotKey arguments (plan 9.2).
     *
     * Settings store the canonical text (`ToString()`), so a hand-edited settings.json is
     * re-validated on load. Parsing is case-insensitive, accepts a few aliases (Control, Meta,
     * Super, PgUp, Del, Esc...) and writes modifiers back in a fixed order: Ctrl, Alt, Shift, Win.
     *
     * Rules: exactly one key, no repeated modifier, and Ctrl, Alt or Win must be part of it
     * (F13 to F24 may stand alone). A bare letter, Shift+letter or F5 would take that key
     * away from every other program, so those are refused. Media keys are not allowed here:
     * they reach us through SMTC (9.1), and registering them too would double-handle them.
     *
     * The virtual-key and modifier numbers are the Win32 values (VK_*, MOD_*), kept here as plain
     * numbers so this stays portable and unit-testable.
     */
    struct HotkeyChord {
        /** MOD_ALT, MOD_CONTROL, MOD_SHIFT, MOD_WIN (winuser.h). */
        enum Modifier : std::uint32_t { Alt = 0x1, Control = 0x2, Shift = 0x4, Win = 0x8 };

        /** OR of Modifier values. */
        std::uint32_t Modifiers = 0;
        /** Win32 virtual-key code (VK_*). 0 = no key. */
        std::uint32_t VirtualKey = 0;

        /** @brief True if a key is set. */
        bool IsValid() const { return VirtualKey != 0; }

        /**
         * @brief Parses "Ctrl+Shift+P". Empty text is an error here; callers treat "" as "off".
         * @param Text The chord text (untrusted: settings.json, the settings page).
         */
        static Result<HotkeyChord> Parse(const QString& Text);

        /**
         * @brief Builds a chord from a Qt key event (the settings page's "press a shortcut" field).
         * @param QtKey Qt::Key value.
         * @param QtModifiers Qt::KeyboardModifiers as an int.
         * @return The chord, or an error if the key isn't one we offer or the rules fail.
         */
        static Result<HotkeyChord> FromQtKey(int QtKey, int QtModifiers);

        /** @brief Canonical text ("Ctrl+Alt+P"); empty for an invalid chord. */
        QString ToString() const;

        /** @brief Same modifiers and key. */
        bool operator==(const HotkeyChord& Other) const = default;
    };
} // namespace unsignedhx
