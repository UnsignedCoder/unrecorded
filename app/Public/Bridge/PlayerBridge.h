#pragma once
#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include <QHash>
#include <QObject>
#include <QSet>
#include <QPoint>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include "engine/Public/Core/EventBus.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Playback/PlaybackController.h"
#include "engine/Public/Playback/SleepTimer.h"

class QQmlEngine;
class QJSEngine;

namespace unsignedhx {
    class Engine;
    class QueueModel;

    /**
     * @brief Now playing + transport controls for QML (player bar, Now Playing, queue panel, mini player).
     *
     * State comes from `Events::PlaybackChanged` (queued to the GUI thread). While playing, a
     * 250 ms GUI timer also reads the controller's snapshot (a cheap, locked copy), so the seek
     * bar moves smoothly between the engine's ~1 Hz events.
     *
     * Phase 7.1 adds: like status with optimistic updates (reverted if the engine refuses),
     * shuffle and repeat (straight on the thread-safe QueueModel), buffered ranges for the
     * seek bar, mute, "save queue as playlist" and the mini player position. Volume, mute and
     * the mini player position persist in settings.json (debounced, read-modify-write like
     * SkinManager, so other keys survive). The output device is an AppSettings key
     * (`playback.output_device`), applied live by SettingsBridge.
     *
     * A seek is optimistic: `position` jumps to the target at once and stale snapshots (still
     * reporting the old position) are ignored until the engine catches up or 3 s pass, so the
     * seek bar never snaps back.
     *
     * @note Every engine-dependent action is injectable (Hooks), so tests run without an engine.
     * @see PlaybackController, QueueModel, docs/ui/QT_UI.md ("Player UI")
     */
    class PlayerBridge : public QObject {
        Q_OBJECT
        QML_ELEMENT
        QML_SINGLETON

        /** "idle", "loading", "buffering", "playing", "paused", "ended", "error". */
        Q_PROPERTY(QString state READ GetState NOTIFY changed)
        /** True while playing or buffering (the play/pause icon). */
        Q_PROPERTY(bool playing READ IsPlaying NOTIFY changed)
        /** A track is loaded. */
        Q_PROPERTY(bool hasTrack READ HasTrack NOTIFY trackChanged)
        /** The current track as a map (same keys as the models' tracks). */
        Q_PROPERTY(QVariantMap track READ GetTrack NOTIFY trackChanged)
        /**
         * The current track's video id ("" if none). Rows compare against this, not `track.videoId`:
         * reading `track` converts the whole map to a JS object in every delegate on each change.
         */
        Q_PROPERTY(QString videoId READ GetVideoId NOTIFY trackChanged)
        /** Position and length in milliseconds. */
        Q_PROPERTY(qint64 position READ GetPosition NOTIFY positionChanged)
        Q_PROPERTY(qint64 duration READ GetDuration NOTIFY changed)
        /** Downloaded parts of the track, [[fromMs, toMs], ...] (Slider.bufferedRanges). */
        Q_PROPERTY(QVariantList bufferedRanges READ GetBufferedRanges NOTIFY bufferedChanged)
        /** "native", "fallback" or "cache". */
        Q_PROPERTY(QString source READ GetSource NOTIFY changed)
        /** YouTube is playing an ad (fallback, free accounts). */
        Q_PROPERTY(bool ad READ IsAd NOTIFY changed)
        /** Last load error ("Song X: not available"), empty if none. */
        Q_PROPERTY(QString lastError READ GetLastError NOTIFY changed)
        /** Slider value 0..1 (the engine applies a cubic, perceptual curve). Kept while muted. */
        Q_PROPERTY(double volume READ GetVolume WRITE setVolume NOTIFY volumeChanged)
        /** Bumped when a track joins the region-unavailable set (bindings that call isUnavailable() read it). 7.14. */
        Q_PROPERTY(int unavailableRevision READ GetUnavailableRevision NOTIFY unavailableChanged)
        /** Output silenced; `volume` is restored on unmute. */
        Q_PROPERTY(bool muted READ IsMuted WRITE setMuted NOTIFY volumeChanged)
        /** Current track's rating: "like", "dislike" or "none" (includes this session's changes). */
        Q_PROPERTY(QString like READ GetLike NOTIFY likeChanged)
        /** Queue shuffle. */
        Q_PROPERTY(bool shuffle READ IsShuffled WRITE setShuffle NOTIFY queueStateChanged)
        /** Queue repeat: "off", "all", "one". */
        Q_PROPERTY(QString repeat READ GetRepeat WRITE setRepeat NOTIFY queueStateChanged)
        /** Where the queue came from: {kind, id, title}; kind is none/playlist/album/artist/radio/search/single. */
        Q_PROPERTY(QVariantMap queueContext READ GetQueueContext NOTIFY queueStateChanged)
        /** Number of queue items. */
        Q_PROPERTY(int queueLength READ GetQueueLength NOTIFY queueStateChanged)
        /** A "save queue as playlist" request is running. */
        Q_PROPERTY(bool savingQueue READ IsSavingQueue NOTIFY savingQueueChanged)
        /** Last mini player window position (screen coordinates), and whether one is saved. */
        Q_PROPERTY(QPoint miniPlayerPosition READ GetMiniPlayerPosition WRITE setMiniPlayerPosition NOTIFY miniPlayerPositionChanged)
        Q_PROPERTY(bool miniPlayerPositionSaved READ IsMiniPlayerPositionSaved NOTIFY miniPlayerPositionChanged)
        /** v22 sleep timer (ADR-0346): running. */
        Q_PROPERTY(bool sleepTimerActive READ IsSleepTimerActive NOTIFY sleepTimerChanged)
        /** "off", "duration" or "endOfTrack". */
        Q_PROPERTY(QString sleepTimerMode READ GetSleepTimerMode NOTIFY sleepTimerChanged)
        /** Time left in ms (duration: until the pause; end of track: of the track, 0 while unknown). */
        Q_PROPERTY(qint64 sleepTimerRemaining READ GetSleepTimerRemaining NOTIFY sleepTimerChanged)
        /** The last 10 s: the volume is fading out. */
        Q_PROPERTY(bool sleepTimerFading READ IsSleepTimerFading NOTIFY sleepTimerChanged)

    public:
        /** Engine-dependent actions; defaults call the Engine. Replaced in tests. */
        struct Hooks {
            /** Rates a track ("like"/"dislike"/"none"); Done runs on any thread. */
            std::function<void(const std::string& VideoId, const QString& Rating, std::function<void(Result<void>)> Done)> Rate;
            /** Creates a playlist holding VideoIds; Done gets its id. Any thread. */
            std::function<void(const std::string& Title, const std::vector<std::string>& VideoIds, std::function<void(Result<std::string>)> Done)> CreatePlaylist;
            /** A Google session is loaded (rating and saving playlists need one). */
            std::function<bool()> IsSignedIn;
            /**
             * Sleep timer request: Mode "duration" (Length), "endOfTrack" or "off". Unset in no-engine
             * mode: the bridge shows the request itself (QML tests, previews).
             */
            std::function<void(const QString& Mode, std::chrono::milliseconds Length)> SetSleepTimer;
        };

        /** @param InEngine The engine, or null (no-engine mode: tests, skin previews). */
        explicit PlayerBridge(Engine* InEngine, QObject* Parent = nullptr);
        /**
         * @brief Test constructor: a bare queue, a settings file (empty = no persistence) and hooks.
         * @param InQueue Queue to drive (may be null).
         * @param InSettingsFile settings.json to read and write.
         * @param InHooks Replacement actions (unset members do nothing).
         */
        PlayerBridge(QueueModel* InQueue, std::filesystem::path InSettingsFile, Hooks InHooks, QObject* Parent = nullptr);
        ~PlayerBridge() override;

        /** QML singleton factory: the engine comes from AppContext. */
        static PlayerBridge* create(QQmlEngine* QmlEngine, QJSEngine* JsEngine);

        QString GetState() const;
        bool IsPlaying() const;
        bool HasTrack() const { return Snapshot.Current.has_value(); }
        QVariantMap GetTrack() const { return TrackMap; }
        QString GetVideoId() const { return CurrentVideoId; }
        qint64 GetPosition() const { return Snapshot.Position.count(); }
        qint64 GetDuration() const { return Snapshot.Duration.count(); }
        QVariantList GetBufferedRanges() const { return Buffered; }
        QString GetSource() const;
        bool IsAd() const { return Snapshot.bAd; }
        QString GetLastError() const;
        double GetVolume() const { return Volume; }
        int GetUnavailableRevision() const { return UnavailableRevision; }

        /** @brief True if the engine reported VideoId as Unplayable / RegionRestricted this session. */
        Q_INVOKABLE bool isUnavailable(const QString& VideoId) const { return Unavailable.contains(VideoId); }
        bool IsMuted() const { return bMuted; }
        QString GetLike() const { return Like; }
        bool IsShuffled() const { return bShuffle; }
        QString GetRepeat() const { return Repeat; }
        QVariantMap GetQueueContext() const { return QueueContextMap; }
        int GetQueueLength() const { return QueueLength; }
        bool IsSavingQueue() const { return bSavingQueue; }
        QPoint GetMiniPlayerPosition() const { return MiniPlayerPos; }
        bool IsMiniPlayerPositionSaved() const { return bMiniPlayerPosSaved; }
        bool IsSleepTimerActive() const { return Sleep.Mode != SleepTimerMode::Off; }
        QString GetSleepTimerMode() const;
        qint64 GetSleepTimerRemaining() const { return Sleep.Remaining.count(); }
        bool IsSleepTimerFading() const { return Sleep.bFading; }

        // --- Sleep timer (v22, ADR-0346) ---
        /** @brief Pause after Minutes (1..1440), fading out over the last 10 s. Replaces a running timer. */
        Q_INVOKABLE void startSleepTimer(int Minutes);
        /** @brief Stop when the current track ends. */
        Q_INVOKABLE void sleepAtEndOfTrack();
        /** @brief Turn the sleep timer off. */
        Q_INVOKABLE void cancelSleepTimer();
        /** @brief Applies an engine sleep-timer state (GUI thread). Public for tests. bEnded: it fired (a toast says so). */
        void ApplySleepTimer(const SleepTimerState& State, bool bEnded);

        // --- Transport ---
        Q_INVOKABLE void togglePause();
        Q_INVOKABLE void next();
        Q_INVOKABLE void previous();
        /** @brief Seeks (optimistic: `position` shows the target immediately). */
        Q_INVOKABLE void seek(qint64 PositionMs);
        Q_INVOKABLE void stop();
        Q_INVOKABLE void setVolume(double Linear);
        Q_INVOKABLE void setMuted(bool bValue);
        Q_INVOKABLE void toggleMute() { setMuted(!bMuted); }

        // --- Rating ---
        /**
         * @brief Rates the current track ("like", "dislike", "none"). Optimistic; reverted with a
         *        toast if it fails. Signed out: a toast explains that rating needs sign-in.
         */
        Q_INVOKABLE void rate(const QString& Rating);
        /** @brief Like, or clear a like. */
        Q_INVOKABLE void toggleLike() { rate(Like == QStringLiteral("like") ? QStringLiteral("none") : QStringLiteral("like")); }
        /** @brief Dislike, or clear a dislike. */
        Q_INVOKABLE void toggleDislike() { rate(Like == QStringLiteral("dislike") ? QStringLiteral("none") : QStringLiteral("dislike")); }

        // --- Queue modes ---
        Q_INVOKABLE void setShuffle(bool bEnabled);
        Q_INVOKABLE void setRepeat(const QString& Mode);
        /** @brief off → all → one → off. */
        Q_INVOKABLE void cycleRepeat();
        /**
         * @brief Saves the queue's tracks (in order, duplicates dropped, at most 5000) as a new
         *        private playlist. `queueSaved(ok, message, playlistId)` follows.
         * @return False (with queueSaved(false, …) already emitted) if signed out or the queue is empty.
         */
        Q_INVOKABLE bool saveQueueAsPlaylist(const QString& Title);

        // --- Mini player ---
        Q_INVOKABLE void setMiniPlayerPosition(const QPoint& Position);

        /** @brief Applies a snapshot (GUI thread). Public so tests can drive the bridge without an engine. */
        void Apply(const PlaybackSnapshot& NewSnapshot);
        /** @brief Re-reads shuffle, repeat, context and length from the queue (GUI thread). */
        void RefreshQueueState();
        /** @brief Writes pending settings now (tests; also runs on destruction). */
        void FlushSettings();

    signals:
        void changed();
        void trackChanged();
        void positionChanged();
        void bufferedChanged();
        void volumeChanged();
        void unavailableChanged();
        /** A playback failure worth a toast: a new LastError, or a track skipped as unavailable. */
        void playbackError(const QString& message, bool regionUnavailable);
        /** The fallback player refused an outdated WebView2 runtime. */
        void webViewOutdated(const QString& detail);
        void likeChanged();
        void queueStateChanged();
        void savingQueueChanged();
        void miniPlayerPositionChanged();
        void sleepTimerChanged();
        /** Result of saveQueueAsPlaylist. */
        void queueSaved(bool ok, const QString& message, const QString& playlistId);
        /** A non-blocking message for the toast area. */
        void toast(const QString& message);

    private:
        void Poll();
        /** Playing, buffering or loading: the states that show the pause icon. */
        static bool IsSnapshotPlaying(const PlaybackSnapshot& S);
        void LoadSettings();
        void ScheduleSave();
        void PushVolume();
        Hooks DefaultHooks();

        Engine* EngineRef = nullptr;
        QueueModel* Queue = nullptr;
        Hooks Actions;
        std::filesystem::path SettingsFile;
        PlaybackSnapshot Snapshot;
        QVariantMap TrackMap;
        /** TrackMap's videoId. */
        QString CurrentVideoId;
        QVariantList Buffered;
        /** Optimistic play/pause: -1 none, 0 paused, 1 playing; shown until the engine agrees or the deadline passes. */
        int PendingPlaying = -1;
        std::chrono::steady_clock::time_point PendingPlayingUntil;
        /** How long a play/pause request may wait for the engine (it can queue behind a stream resolve). */
        static constexpr std::chrono::seconds PlayPauseGrace{10};
        std::uint64_t CurrentItemId = 0;
        /** Videos the engine refused as unplayable in this region (mirrors the snapshot's list). */
        QSet<QString> Unavailable;
        int UnavailableRevision = 0;
        double Volume = 1.0;
        bool bMuted = false;
        QString Like = QStringLiteral("none");
        /** Ratings changed this session, by video id (queue items keep their original status). */
        QHash<QString, QString> LikeOverrides;
        bool bShuffle = false;
        QString Repeat = QStringLiteral("off");
        QVariantMap QueueContextMap;
        int QueueLength = 0;
        bool bSavingQueue = false;
        QPoint MiniPlayerPos;
        bool bMiniPlayerPosSaved = false;
        /** The engine's sleep timer as last reported. */
        SleepTimerState Sleep;
        /** Routes a sleep-timer request to the engine, the hook or (no-engine mode) the bridge itself. */
        void RequestSleepTimer(const QString& Mode, std::chrono::milliseconds Length);
        /** Optimistic seek target (-1 = none) and when to stop waiting for the engine to reach it. */
        qint64 PendingSeekMs = -1;
        std::chrono::steady_clock::time_point PendingSeekUntil;
        bool bSettingsDirty = false;
        QTimer PositionTimer;
        QTimer SaveTimer;
        std::vector<EventSubscription> Subscriptions;
    };
} // namespace unsignedhx
