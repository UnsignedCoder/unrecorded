#pragma once
#include <cstdint>
#include <string>

#include "engine/Public/Playback/PlaybackController.h"

namespace unsignedhx {
    /**
     * @brief What a system media session shows about playback, built from the engine's own
     *        PlaybackSnapshot (Android's media session, ROADMAP 14.3.1, ADR-0330).
     *
     * The Qt-free twin of the desktop's `MediaSessionState` (app/, plan 9.1): the Android
     * PlaybackService runs with no Qt UI alive, so it can't use the Qt one. Status uses the same
     * values and the same mapping (a parity test in tests/app checks every PlayerState). Pure, so
     * it's unit-tested without Android.
     */
    struct PlaybackSessionState {
        /** Same order and values as MediaSessionState::Status (Windows.Media.MediaPlaybackStatus). */
        enum class Status : std::uint8_t { Closed = 0, Changing = 1, Stopped = 2, Playing = 3, Paused = 4 };

        /** Playback status. */
        Status PlaybackStatus = Status::Closed;
        /** The engine's raw state, for a session that tells Loading from Buffering or shows an Error. */
        PlayerState Raw = PlayerState::Idle;
        /** Track title (empty when nothing is loaded). */
        std::string Title;
        /** "Artist A, Artist B". */
        std::string Artist;
        /** Album name, if known. */
        std::string Album;
        /** https artwork URL from the track; fetched only through the engine's ThumbnailCache. */
        std::string ArtworkUrl;
        /** Current video id. */
        std::string VideoId;
        /** Queue item id (a replay of the same song is a new item). */
        std::uint64_t ItemId = 0;
        /** Position and length in ms (length 0 = unknown). */
        std::int64_t PositionMs = 0;
        std::int64_t DurationMs = 0;
        /** The track is liked (the session's Like button shows filled). */
        bool bLiked = false;
        /** A next item exists (or repeat-all wraps). Previous is always offered: it restarts the track. */
        bool bHasNext = false;
        /** Last load error shown to the user (empty if none). */
        std::string Error;

        /**
         * @brief Maps a snapshot.
         * @param Snapshot The controller's snapshot.
         * @param bHasNext Whether the queue has a next item (QueueModel::PeekNext).
         * @param bLiked The like state the session shows (the track's own, or what the user just set).
         */
        static PlaybackSessionState FromSnapshot(const PlaybackSnapshot& Snapshot, bool bHasNext, bool bLiked);

        /** @brief A track is loaded or cued. */
        bool HasTrack() const { return PlaybackStatus != Status::Closed; }
        /** @brief Audio is playing right now. */
        bool IsPlaying() const { return PlaybackStatus == Status::Playing; }
        /**
         * @brief Playing or about to (loading, buffering): what the wake and Wi-Fi locks follow
         *        (ROADMAP 14.3.5) and what keeps the service in the foreground.
         */
        bool WantsPlayback() const { return PlaybackStatus == Status::Playing || PlaybackStatus == Status::Changing; }
        /** @brief Seeking makes sense: something is loaded and its length is known. */
        bool CanSeek() const { return HasTrack() && DurationMs > 0; }
    };
} // namespace unsignedhx
