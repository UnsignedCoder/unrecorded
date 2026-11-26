#pragma once
#include <QString>
#include <QVariantMap>

namespace unsignedhx {
    /**
     * @brief What the Windows surfaces (SMTC overlay, taskbar button, tray tooltip, power
     *        request, Discord) show about playback, derived from the player in one place
     *        (plan 9.1, 9.3, 9.4, 9.6).
     *
     * Pure: built from PlayerBridge's state name, track map, position and duration, so the
     * mapping is unit-tested without Windows.
     */
    struct MediaSessionState {
        /** Same order and values as Windows.Media.MediaPlaybackStatus. */
        enum class Status { Closed = 0, Changing = 1, Stopped = 2, Playing = 3, Paused = 4 };
        /** Taskbar progress look (TBPF_* in spirit). */
        enum class Progress { None, Normal, Paused };

        /** Playback status. */
        Status PlaybackStatus = Status::Closed;
        /** Track title (empty when nothing is loaded). */
        QString Title;
        /** "Artist A, Artist B". */
        QString Artist;
        /** Album name, if known. */
        QString Album;
        /** https artwork URL from the track (fetched through the engine's ThumbnailCache, never handed to Windows as a URL). */
        QString ArtworkUrl;
        /** Current video id. */
        QString VideoId;
        /** Position and length in ms (length 0 = unknown). */
        qint64 PositionMs = 0;
        qint64 DurationMs = 0;

        /**
         * @brief Maps the player's state.
         * @param State PlayerBridge::state ("idle", "loading", "buffering", "playing", "paused", "ended", "error").
         * @param Track PlayerBridge::track (videoId, title, artistsText, albumName, thumbnail).
         * @param PositionMs Position in ms.
         * @param DurationMs Length in ms.
         */
        static MediaSessionState FromPlayer(const QString& State, const QVariantMap& Track, qint64 PositionMs, qint64 DurationMs);

        /** @brief A track is loaded (the overlay and toolbar have something to show). */
        bool HasTrack() const { return PlaybackStatus != Status::Closed; }
        /** @brief Audio is actually playing right now (the only time we hold off sleep). */
        bool IsPlaying() const { return PlaybackStatus == Status::Playing; }
        /** @brief The play/pause button should offer "pause" (playing or about to). */
        bool ShowsPause() const { return PlaybackStatus == Status::Playing || PlaybackStatus == Status::Changing; }
        /** @brief Taskbar progress: normal while playing or loading, paused when paused, none otherwise. */
        Progress TaskbarProgress() const;
        /** @brief "Title – Artist", or the app name; at most MaxTooltip characters. */
        QString Tooltip(const QString& AppName) const;

        /** Longest tray tooltip (NOTIFYICONDATAW::szTip holds 128 including the terminator). */
        static constexpr int MaxTooltip = 127;
    };
} // namespace unsignedhx
