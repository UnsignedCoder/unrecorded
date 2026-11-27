#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace unsignedhx {
    /** @brief Model output prepared for display. */
    struct SafeRendering {
        /**
         * Qt StyledText built by us from escaped text, using only `<b> <i> <tt> <br> <a href="link:N">`.
         * Nothing from the model is ever markup: every `<`, `>`, `&` and `"` it wrote is escaped.
         * There is never an `<img>` (StyledText would fetch its URL: a zero-click leak).
         */
        std::string StyledText;
        /** Same content as plain text (accessibility, copy, the plain-text setting). */
        std::string PlainText;
        /** Targets of `link:N` (index N). Only https URLs on the allowlisted hosts; opened after a confirmation showing the full URL. */
        std::vector<std::string> Links;
        /** Characters removed as invisible carriers (Tag, bidi, zero-width): the UI can warn when non-zero. */
        std::size_t RemovedInvisible = 0;
    };

    /**
     * @brief The assistant's safe Markdown subset (plan 13.7, AI_AND_MCP §3 "Rendering").
     *
     * Supported: paragraphs, line breaks, `#` headings (bold), `-`/`*` bullets, numbered lines (as
     * written), fenced code and `inline code` (monospace), `**bold**`, `*italic*` / `_italic_`.
     * Links: `[text](url)` and bare `https://` URLs become clickable **only** when the URL is
     * https on an allowlisted host (by default music.youtube.com, www.youtube.com, youtube.com,
     * the same hosts ExternalUrlGuard lets through); any other link is shown as plain text with
     * its URL visible, never clickable. Images (`![alt](url)`) are shown as "[image: alt]" and
     * never loaded. Raw HTML is shown as text. Invisible carriers are removed first
     * (UntrustedText::Clean).
     *
     * Precedents this answers: Markdown-image exfiltration (Bard 2023, Writer.com 2023, ChatGPT
     * url_safe bypasses, GitHub Copilot "CamoLeak" 2025) and links that smuggle data in query
     * strings (Slack AI 2024, M365 Copilot ASCII smuggling 2024).
     */
    class SafeMarkdown {
    public:
        /** @brief Hosts whose https links may become clickable (exact match, lower-case). */
        static std::vector<std::string> DefaultLinkHosts();

        /**
         * @brief Renders Text.
         * @param Text Model output (untrusted).
         * @param LinkHosts Clickable hosts (exact, lower-case).
         * @param MaxBytes Input cap (longer text is cut).
         */
        static SafeRendering Render(std::string_view Text, const std::vector<std::string>& LinkHosts = DefaultLinkHosts(), std::size_t MaxBytes = 64 * 1024);

        /**
         * @brief True if Url is `https://<allowlisted host>[/path]`: no user info, no port, no
         *        backslash, ASCII only.
         */
        static bool IsClickable(std::string_view Url, const std::vector<std::string>& LinkHosts);

        /** @brief Plain text without any Markdown syntax (Liner Notes narrative, share text). */
        static std::string ToPlainText(std::string_view Text, std::size_t MaxBytes = 16 * 1024);
    };
} // namespace unsignedhx
