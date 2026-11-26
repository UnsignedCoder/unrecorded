#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Lyrics/Lyrics.h"

namespace unsignedhx {
    class Engine;

    /**
     * @brief The seam between the lyrics view (LyricsModel) and whatever supplies lyrics (plan 8.4).
     *
     * The view never talks to the Engine directly: it gets one of these, so tests hand it fakes
     * and the Phase 8 engine merge changes only MakeEngineLyricsBackend(). Every member may be
     * empty; an empty member means "not available" (no fetch, no persistence, clock at 0).
     *
     * @note Fetch's Done may run on any thread (the model marshals it to the GUI thread).
     *       Clock and Locate run on the GUI thread once per display frame at most, so they must
     *       be cheap and must not block.
     * @see docs/engine/LYRICS.md ("Lyrics view")
     */
    struct LyricsBackend {
        /** Completion of a fetch: the document, nullopt when the track has no lyrics, or an error. */
        using FetchDone = std::function<void(Result<std::optional<Lyrics::Document>>)>;

        /** Fetches the lyrics of a track (any thread may call Done). */
        std::function<void(const std::string& VideoId, FetchDone Done)> Fetch;
        /** Persists the user's per-track offset nudge in ms (positive = lyrics later). */
        std::function<void(const std::string& VideoId, std::int64_t OffsetMs)> SetOffset;
        /** The playhead in track time (ms). Must be cheap: the view reads it about ten times a second. */
        std::function<std::int64_t()> Clock;
        /** Lyrics::Locate (tests pass a fake): the cursor for a position in track time. */
        std::function<Lyrics::Cursor(const Lyrics::Document& Doc, std::int64_t PositionMs)> Locate;
    };

    /**
     * @brief The backend the app uses: the Engine's lyrics, offset and clock.
     * @param InEngine The engine, or null (an empty backend: no lyrics, clock at 0).
     */
    LyricsBackend MakeEngineLyricsBackend(Engine* InEngine);

    /**
     * @brief Converts plain lyrics text into an unsynced document: one Line per text line, blank
     *        lines start a new verse and are dropped. Used by the temporary adapter and tests.
     * @param VideoId The track.
     * @param Text The lyrics, lines separated by \n (\r\n tolerated).
     * @param Attribution Source line shown under the lyrics ("Source: LyricFind").
     */
    Lyrics::Document PlainLyricsToDocument(const std::string& VideoId, const std::string& Text, const std::string& Attribution);
} // namespace unsignedhx
