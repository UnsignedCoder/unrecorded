#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace unsignedhx::Lyrics {

    /**
     * @brief Where a lyrics document came from, in provider-chain order (8.1).
     * @see docs/engine/LYRICS.md
     */
    enum class Source {
        /** YouTube Music's own time-synced lyrics (8.1.1). */
        YtmTimed,
        /** LRCLIB synced or plain lyrics (8.1.2). */
        Lrclib,
        /** YouTube Music plain lyrics: unsynced, still shareable (8.1.3). */
        YtmPlain,
    };

    /** @brief One timed word (enhanced LRC `<mm:ss.xx>` tags or provider word timing). */
    struct Word {
        /** Start, in track time (ms, before the user offset). */
        std::int64_t StartMs = 0;
        /** End: the next word's start, or the line's end for the last word. */
        std::int64_t EndMs = 0;
        /** The word, including its trailing space if it had one. */
        std::string Text;
    };

    /** @brief One lyric line. In an unsynced document StartMs and EndMs are 0. */
    struct Line {
        /** Start, in track time (ms, before the user offset). */
        std::int64_t StartMs = 0;
        /** End: the next line's start, or the track's end for the last line. */
        std::int64_t EndMs = 0;
        /** The whole line as displayed. */
        std::string Text;
        /** Word timing; empty when the source only times lines. */
        std::vector<Word> Words;
        /** Verse index (blank lines or gaps over 4 s start a new verse); "select verse" uses it. */
        int Verse = 0;
    };

    /**
     * @brief The lyrics of one track, normalised from whichever provider answered.
     *
     * Times are track time. The user's per-track nudge (8.2.3) is kept separately in OffsetMs
     * and applied by LyricsSync, so changing it never re-parses anything.
     */
    struct Document {
        /** The track. */
        std::string VideoId;
        /** Lines in display order. */
        std::vector<Line> Lines;
        /** True when lines carry real times (false for plain lyrics). */
        bool bSynced = false;
        /** True when at least one line has word timing (karaoke wipe). */
        bool bWordTimed = false;
        /** Which provider answered. */
        Source Origin = Source::YtmPlain;
        /** Attribution shown under the lyrics, e.g. "Source: LyricFind" or "LRCLIB". */
        std::string Attribution;
        /** User nudge for this track in ms (positive = lyrics later), ±50 ms steps, persisted. */
        std::int64_t OffsetMs = 0;
    };

    /**
     * @brief Where the playhead is in a document: what LyricsSync answers per display frame (8.3).
     * @see Lyrics::Locate
     */
    struct Cursor {
        /** Active line, or -1 before the first line (or for unsynced lyrics). */
        int LineIndex = -1;
        /** 0..1 through the active line (smooth per-line fill). */
        float LineProgress = 0.0f;
        /** Active word in the active line, or -1 if the line has no word timing. */
        int WordIndex = -1;
        /** 0..1 through the active word (karaoke wipe). */
        float WordProgress = 0.0f;
        /** True in an instrumental gap (no line for over 4 s): the view shows the gap indicator. */
        bool bInGap = false;
        /** 0..1 through the gap (the indicator's dots fill with it). */
        float GapProgress = 0.0f;
    };

    /**
     * @brief Finds the active line and word for a playhead position with a binary search.
     *        Pure and allocation-free, so the view can call it every frame.
     * @param Doc The lyrics.
     * @param PositionMs Playhead in track time (from the audio sample clock).
     * @return The cursor; LineIndex -1 for unsynced documents.
     */
    Cursor Locate(const Document& Doc, std::int64_t PositionMs);

} // namespace unsignedhx::Lyrics
