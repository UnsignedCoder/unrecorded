#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "engine/Public/Lyrics/Lyrics.h"

namespace unsignedhx::Lyrics {

    /**
     * @brief Caps that keep the parsers bounded on hostile input (LRCLIB and YouTube answers are
     *        untrusted network data). Real lyrics are a few KB and well under 200 lines.
     * @see docs/engine/LYRICS.md (LrcParser), docs/SECURITY.md (M8)
     */
    namespace Limits {
        /** Input larger than this is refused (empty document). */
        inline constexpr std::size_t MaxInputBytes = 1024 * 1024;
        /** Source lines read; the rest of the input is ignored. */
        inline constexpr std::size_t MaxSourceLines = 20'000;
        /** Lines in a document (after repeated timestamps are expanded). */
        inline constexpr std::size_t MaxLines = 5'000;
        /** Leading `[mm:ss.xx]` timestamps honoured on one source line. */
        inline constexpr std::size_t MaxTimestampsPerLine = 64;
        /** Words with timing on one line; a longer line keeps its text but loses word timing. */
        inline constexpr std::size_t MaxWordsPerLine = 256;
        /** Bytes of text kept per line (cut on a UTF-8 boundary). */
        inline constexpr std::size_t MaxLineBytes = 2'048;
        /** Largest time accepted anywhere: 24 hours. Later stamps are clamped to it. */
        inline constexpr std::int64_t MaxTimeMs = 24ll * 60 * 60 * 1000;
        /** `[offset:]` tags beyond ±10 minutes are clamped. */
        inline constexpr std::int64_t MaxFileOffsetMs = 10ll * 60 * 1000;
    } // namespace Limits

    /**
     * @brief Parses LRC text into a Document (plan 8.2.1, 8.2.2).
     *
     * Understands:
     * - line stamps `[mm:ss]`, `[mm:ss.x]`, `[mm:ss.xx]`, `[mm:ss.xxx]` and `[mm:ss:xx]`, several
     *   on one line for repeated lines (`[00:12.00][01:40.00]Chorus`);
     * - enhanced word stamps `<mm:ss.xx>` (a trailing stamp with no text ends the last word);
     * - `[offset:±ms]`, folded into every time (positive = lyrics earlier, as the LRC spec says);
     * - metadata tags (`[ar:]`, `[ti:]`, `[al:]`, `[length:]`, `[by:]`, ...) are ignored.
     *
     * Lines are sorted by time (stable). EndMs is the next line's start, an empty timed line's
     * stamp (the usual "instrumental break" marker, which is dropped), a trailing word stamp, or
     * the track's end. A blank source line or a gap over 4 s starts a new verse.
     *
     * Without a single valid line stamp the text is treated as plain lyrics (bSynced false).
     * Never throws; garbage in gives a (possibly empty) document out.
     *
     * @param Text LRC text (UTF-8; invalid bytes become U+FFFD, control characters are dropped).
     * @param TrackDurationMs Track length for the last line's EndMs; 0 or less if unknown.
     * @return The document. VideoId, Origin, Attribution and OffsetMs are left for the caller.
     */
    Document ParseLrc(std::string_view Text, std::int64_t TrackDurationMs);

    /**
     * @brief Plain (unsynced) lyrics: one Line per non-empty text line, blank lines start verses.
     *        Brackets are kept as text (`[Chorus]`), nothing is read as a time.
     * @param Text Lyrics text (UTF-8, sanitised as in ParseLrc).
     */
    Document ParsePlain(std::string_view Text);

} // namespace unsignedhx::Lyrics
