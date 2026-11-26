#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "engine/Public/Lyrics/Lyrics.h"

/**
 * Helpers shared by the lyrics parsers and Lyrics::Locate (engine-private).
 * The two thresholds live here so the parser's verse grouping and the cursor's gap
 * detection can never disagree about what a "gap" is.
 */
namespace unsignedhx::Lyrics::Detail {

    /** A stretch with no sung line longer than this is an instrumental gap (and a verse break). */
    inline constexpr std::int64_t GapThresholdMs = 4'000;

    /**
     * A line that runs right up to the next one (no explicit end) is treated as sung for at most
     * this long; after that it is "long past" and the rest of the stretch can be a gap.
     */
    inline constexpr std::int64_t LineHoldMs = 8'000;

    /**
     * @brief True for text that holds no words: empty, whitespace, or only music notes
     *        (U+2669..U+266C, which YouTube uses for instrumental stretches).
     * @param Text UTF-8 text. Allocation-free.
     */
    bool IsInstrumentalText(std::string_view Text);

    /**
     * @brief When line Index stops being sung, for gap detection and the line fill.
     *
     * An instrumental line ends at its start. A line whose EndMs reaches the next line's start
     * (or the last line) is capped at StartMs + LineHoldMs; an explicit earlier end is trusted.
     * Never earlier than StartMs. Allocation-free.
     * @param Lines Lines sorted by StartMs.
     * @param Index A valid index into Lines.
     */
    std::int64_t EffectiveEnd(const std::vector<Line>& Lines, std::size_t Index);

    /**
     * @brief Makes untrusted text safe to display: invalid UTF-8 becomes U+FFFD, control
     *        characters are dropped (tab becomes a space), a leading BOM is removed, and the
     *        result is cut to MaxBytes on a code point boundary.
     * @param Text Raw bytes.
     * @param MaxBytes Output cap in bytes.
     */
    std::string SanitizeText(std::string_view Text, std::size_t MaxBytes);

    /** @brief Text without leading and trailing ASCII whitespace. */
    std::string_view Trim(std::string_view Text);

    /** @brief a + b, clamped to the int64 range (no signed overflow). */
    std::int64_t SaturatingAdd(std::int64_t A, std::int64_t B);

    /** @brief A word as a source gives it, before the document is assembled. */
    struct TimedWord {
        /** Start (track time, already within 0..Limits::MaxTimeMs). */
        std::int64_t StartMs = 0;
        /** An end the source states (a following empty stamp); otherwise the next word's start. */
        std::optional<std::int64_t> ExplicitEndMs;
        /** Text with its spacing. */
        std::string Text;
    };

    /** @brief A timed line as a source gives it (LRC line, YouTube cue), in any order. */
    struct TimedLine {
        /** Start (track time, already within 0..Limits::MaxTimeMs). */
        std::int64_t StartMs = 0;
        /** An end the source states (trailing word stamp, cue end); otherwise the next line's start. */
        std::optional<std::int64_t> ExplicitEndMs;
        /** Display text (sanitised). */
        std::string Text;
        /** Word timing in order, or empty. */
        std::vector<TimedWord> Words;
        /** A blank source line came before this one (verse break). */
        bool bBreakBefore = false;
        /** Empty or music-note text: an instrumental marker, not a displayed line. */
        bool bMarker = false;
    };

    /**
     * @brief The shared second half of every synced parser (ADR-0040): stable sort by start,
     *        instrumental markers turned into line ends and verse breaks, EndMs filled in, words
     *        clamped into their line, verses numbered. Returns a document with bSynced true.
     * @param Lines Source lines (moved from).
     * @param TrackDurationMs Track length for the last line; 0 if unknown.
     */
    Document AssembleTimed(std::vector<TimedLine> Lines, std::int64_t TrackDurationMs);

} // namespace unsignedhx::Lyrics::Detail
