#pragma once
#include <QString>
#include <QStringList>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief The app's own command line, validated (plan 9.5, 9.6).
     *
     * The grammar is closed. Exactly one of:
     * - nothing (a normal start),
     * - `--autostart` (the HKCU Run key starts us this way: minimised, or hidden in the tray),
     * - `--url <link>` (the protocol handler and "open with"), and nothing after the link.
     *
     * Anything else is refused as a whole: unknown flags, a flag after `--url <link>`, two
     * links, `--url` with no value, `--url=...`. That is the defence against the protocol-handler
     * argument injection class (a URL that smuggles `" --some-flag` past the quoting in
     * `"exe" --url "%1"`, as in CVE-2018-1000006 Electron, CVE-2019-1636 Webex and the Teams
     * and Zoom variants): an extra argument means the command line was tampered with, so none
     * of it is acted on. The link itself still goes through LinkRouter::Parse.
     *
     * @note Qt never sees these: main() hands QGuiApplication the program name only.
     * @see docs/SECURITY.md (M9 part 1), ADR-0048
     */
    struct LaunchArguments {
        /** Started by the Run key. */
        bool bAutostart = false;
        /** The raw link after --url (still untrusted: parse it with LinkRouter). Empty if none. */
        QString Url;

        /** The flag the protocol handler and Run key use for links. */
        static constexpr const char* UrlFlag = "--url";
        /** The flag the Run key uses. */
        static constexpr const char* AutostartFlag = "--autostart";

        /**
         * @brief Validates the arguments after the program name.
         * @param Args argv[1..] (already split by CommandLineToArgvW on Windows).
         * @return The arguments, or InvalidArgument naming the first problem (never echoing the link).
         */
        static Result<LaunchArguments> Parse(const QStringList& Args);

        /** @brief Back to argv form (what a second instance forwards to the first). */
        QStringList ToArgs() const;

        /**
         * @brief The registry command for the protocol handler: `"<exe>" --url "%1"`.
         * @param ExePath Absolute path to the executable (native separators).
         */
        static QString ProtocolCommand(const QString& ExePath);
        /** @brief The Run key value: `"<exe>" --autostart`. */
        static QString AutostartCommand(const QString& ExePath);
    };
} // namespace unsignedhx
