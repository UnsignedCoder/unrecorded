#pragma once
#include <cstddef>
#include <string>
#include <string_view>

namespace unsignedhx::Mcp {
    /** @brief Length caps for third-party strings in tool output (AI_AND_MCP M1). In code points. */
    inline constexpr std::size_t MaxTitleChars = 200;
    /** @brief Cap for artist/album names. */
    inline constexpr std::size_t MaxNameChars = 120;
    /** @brief Cap for search_catalog queries (input). */
    inline constexpr std::size_t MaxQueryChars = 100;

    /**
     * @brief Makes an untrusted string (title, artist, playlist name) safe to put in a structured
     *        tool-output field.
     *
     * - invalid UTF-8 becomes U+FFFD
     * - removed: every character IsInvisibleOrHostile() names (the one list the MCP output and
     *   the assistant's UntrustedText share)
     * - newlines, tabs and runs of whitespace collapse to one space; the ends are trimmed
     * - capped at MaxChars code points, with "…" appended when cut
     *
     * It does not try to detect "instructions": text stays text. The defence is that it only ever
     * appears as a value in a field, never in prose we write (see the tool descriptions).
     *
     * @param Text Untrusted UTF-8.
     * @param MaxChars Cap in code points.
     */
    std::string SanitizeText(std::string_view Text, std::size_t MaxChars = MaxTitleChars);

    /**
     * @brief The one list of characters that are invisible, reorder text or can smuggle a hidden
     *        payload, shared by SanitizeText and UntrustedText::Clean so the two filters can't drift.
     *
     * C0/C1 controls and DEL (callers that keep newlines or tabs check them first), bidi controls
     * (U+061C, U+200E/F, U+202A–U+202E, U+2066–U+2069), zero-width and invisible format
     * characters (U+00AD, U+180E, U+200B–U+200D, U+2060–U+2065, U+FEFF, U+FFF9–U+FFFB), Unicode
     * tag characters (U+E0000–U+E007F, the "ASCII smuggling" channel), variation selectors
     * (U+FE00–U+FE0F and U+E0100–U+E01EF, which can carry one byte each), private-use characters
     * and noncharacters.
     *
     * @param Cp A Unicode code point.
     */
    bool IsInvisibleOrHostile(char32_t Cp);

    /** @brief True for a YouTube video id: `^[A-Za-z0-9_-]{11}$`. */
    bool IsVideoId(std::string_view Id);
    /** @brief True for an artist channel id: `^UC[A-Za-z0-9_-]{22}$`. */
    bool IsArtistId(std::string_view Id);

    /**
     * @brief Checks a search query: 1..MaxQueryChars code points of valid UTF-8 with no control,
     *        bidi, zero-width, tag or private-use characters (the query is shown in the activity
     *        log, so it must render as what it is).
     */
    bool IsPlainQuery(std::string_view Query);
} // namespace unsignedhx::Mcp
