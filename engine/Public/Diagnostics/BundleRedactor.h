#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace unsignedhx {

    /**
     * @brief Second redaction pass for everything that leaves the machine in a diagnostic
     *        bundle (plan 9.9).
     *
     * Logs were already redacted when they were written (Logger::Redact), but the bundle is
     * meant to be attached to a public bug report, so it is redacted again on the way out with
     * the Logger's filter plus rules the Logger doesn't need:
     * - header and key/value forms of credentials in any case and quoting (`Cookie:`,
     *   `Set-Cookie:`, `Authorization`, `X-Goog-Visitor-Id`, `visitorData`, `SAPISID*`,
     *   `*_token`, `poToken`/`pot`, `datasyncId`, ...), in headers, JSON and query strings;
     * - auth schemes (`Bearer`, `SAPISIDHASH`, `SAPISID1PHASH`, `SAPISID3PHASH`) and token
     *   shapes (`ya29.` OAuth access tokens, `1//` refresh tokens);
     * - e-mail addresses;
     * - the signed-in account's name and handle (given in the context, read from the account
     *   the engine knows; never hardcoded), case-insensitively;
     * - absolute paths under the user profile, replaced with `%USERPROFILE%` (backslashes,
     *   forward slashes and JSON-escaped backslashes; also any `X:\Users\<name>`).
     *
     * Every scan is linear in the input (no std::regex; see the M0 ReDoS finding).
     *
     * @note Thread-safe: Redact() is const and keeps no state between calls.
     * @see docs/PLATFORM_WINDOWS.md (Diagnostic bundle), BundleRedactorTests
     */
    class BundleRedactor {
    public:
        /** @brief What to scrub besides the fixed rules. */
        struct Context {
            /** Account name, handle and the like. Entries shorter than 3 characters are ignored (they'd erase ordinary words). */
            std::vector<std::string> AccountIdentifiers;
            /** The user profile folder (`C:\Users\Name`), UTF-8. Empty = only the generic `X:\Users\<name>` rule. */
            std::string UserProfileDir;
        };

        /** @param InContext Account identifiers and the profile folder for this bundle. */
        explicit BundleRedactor(Context InContext);

        /**
         * @brief Redacts a log, crash report or summary.
         * @param Text UTF-8 text (any size; binary is tolerated byte-wise).
         * @return The text with secrets replaced by `<redacted>`, e-mails by `<email>`, account
         *         identifiers by `<account>` and profile paths by `%USERPROFILE%`.
         */
        std::string Redact(std::string_view Text) const;

    private:
        /** Account identifiers worth matching (trimmed, length >= 3, with and without a leading '@'). */
        std::vector<std::string> Identifiers;
        /** Spellings of the profile folder to replace, longest first. */
        std::vector<std::string> ProfileSpellings;
    };

} // namespace unsignedhx
