#pragma once
#include <optional>
#include <string>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief Per-user (HKCU only) registration of the `unrecorded://` protocol and the
     *        autostart Run value (plan 9.5, 9.6).
     *
     * Nothing is ever written to HKLM or HKCR directly, and nothing is written unless the user
     * turns the option on in Settings; turning it off deletes exactly what we wrote.
     *
     * The protocol key (`<ClassesRoot>\unrecorded`) gets: `(Default) = "URL:Unrecorded link"`,
     * `URL Protocol = ""`, `DefaultIcon = "<exe>",0` and
     * `shell\open\command = "<exe>" --url "%1"` (LaunchArguments::ProtocolCommand). The exe path is
     * quoted so a path with spaces can't be split into another program, and the app refuses any
     * argument after `--url <link>`.
     *
     * The Run value is `"<exe>" --autostart` under `<RunKey>\Unrecorded`.
     *
     * Key paths are parameters so the tests use a throwaway subkey instead of the real ones.
     */
    class ShellRegistration {
    public:
        /** HKCU-relative path of the per-user classes root. */
        static constexpr const wchar_t* DefaultClassesRoot = L"Software\\Classes";
        /** HKCU-relative path of the Run key. */
        static constexpr const wchar_t* DefaultRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
        /** The protocol (key name under the classes root). */
        static constexpr const wchar_t* ProtocolName = L"unrecorded";
        /** The Run value name. */
        static constexpr const wchar_t* RunValueName = L"Unrecorded";

        /**
         * @param InClassesRoot HKCU-relative classes root (tests pass a scratch key).
         * @param InRunKey HKCU-relative Run key (tests pass a scratch key).
         */
        explicit ShellRegistration(std::wstring InClassesRoot = DefaultClassesRoot, std::wstring InRunKey = DefaultRunKey);

        /** @brief Writes the protocol keys for ExePath. */
        Result<void> RegisterProtocol(const std::wstring& ExePath) const;
        /** @brief Deletes the protocol key tree (no error if it isn't there). */
        Result<void> UnregisterProtocol() const;
        /** @brief The registered open command, if any. */
        std::optional<std::wstring> GetProtocolCommand() const;

        /** @brief Writes the Run value for ExePath. */
        Result<void> EnableAutostart(const std::wstring& ExePath) const;
        /** @brief Deletes the Run value (no error if it isn't there). */
        Result<void> DisableAutostart() const;
        /** @brief The Run value, if any. */
        std::optional<std::wstring> GetAutostartCommand() const;

        /** @brief Full path of the running executable. */
        static std::wstring CurrentExePath();

    private:
        /** HKCU-relative classes root. */
        std::wstring ClassesRoot;
        /** HKCU-relative Run key. */
        std::wstring RunKey;
    };
} // namespace unsignedhx
