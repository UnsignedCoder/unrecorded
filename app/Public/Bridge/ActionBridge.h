#pragma once
#include <functional>
#include <optional>
#include <vector>

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include "engine/Public/Core/EventBus.h"

class QQmlEngine;
class QJSEngine;

namespace unsignedhx {
    class Engine;
    struct LibrarySnapshot;
    struct DownloadItem;

    /**
     * @brief The actions behind every track and card context menu (plan 7.11), as a QML singleton (`Actions`).
     *
     * TrackMenu and CardMenu (app/qml/design) call these: play next, add to queue, add to a
     * playlist, download (pin), share link. Every id that comes from QML is validated before it
     * reaches the engine or the clipboard (IsValidVideoId and friends): a skin or a parser bug
     * can hand us any string, and a share link must only ever be a music.youtube.com URL built
     * from a well-formed id.
     *
     * Results arrive on engine workers and cross to the GUI thread with PostToGui. Confirmations
     * and failures are reported through `toast(message)`, which the shell shows in its ToastHost.
     *
     * @note Works with no engine (QML tests): commands are ignored, the pure helpers still work.
     * @see docs/ui/QT_UI.md (Context menus), ADR-0032
     */
    class ActionBridge : public QObject {
        Q_OBJECT
        QML_NAMED_ELEMENT(Actions)
        QML_SINGLETON

        /** Playlists the user owns (can add to), from the library snapshot: [{playlistId, title, subtitle, thumbnail}]. */
        Q_PROPERTY(QVariantList editablePlaylists READ GetEditablePlaylists NOTIFY playlistsChanged)
        /** Offline downloads, most recent first: [{videoId, bytes, title, artistsText, thumbnail}]. */
        Q_PROPERTY(QVariantList downloads READ GetDownloads NOTIFY downloadsChanged)
        /** Bumped whenever the set of downloads changes (bindings that call isDownloaded() read it). */
        Q_PROPERTY(int downloadsRevision READ GetDownloadsRevision NOTIFY downloadsChanged)
        /** Downloads that aren't finished: the running one, the queue in order, then the failed ones: [{videoId, title, artistsText, thumbnail, state, error}]. */
        Q_PROPERTY(QVariantList downloadQueue READ GetDownloadQueue NOTIFY downloadQueueChanged)
        /** {pending, failed, done, total, waitingForNetwork} of the download queue. */
        Q_PROPERTY(QVariantMap downloadSummary READ GetDownloadSummary NOTIFY downloadQueueChanged)
        /** Bumped whenever a download's state or progress changes (bindings that call downloadStatus() read it). */
        Q_PROPERTY(int downloadActivity READ GetDownloadActivity NOTIFY downloadActivityChanged)

    public:
        /** @param InEngine The engine, or null (no-engine mode). */
        explicit ActionBridge(Engine* InEngine, QObject* Parent = nullptr);
        ~ActionBridge() override;

        /** QML singleton factory: the engine comes from AppContext. */
        static ActionBridge* create(QQmlEngine* QmlEngine, QJSEngine* JsEngine);

        // --- Id validation (pure) ---
        /** @brief 11 characters of [A-Za-z0-9_-]. */
        static bool IsValidVideoId(const QString& Id);
        /** @brief A playlist id (optionally "VL"-prefixed): 2..128 characters of [A-Za-z0-9_-]. */
        static bool IsValidPlaylistId(const QString& Id);
        /** @brief A browse id (albums "MPRE...", artists "UC...", ...): 2..128 characters of [A-Za-z0-9_-]. */
        static bool IsValidBrowseId(const QString& Id);
        /**
         * @brief The music.youtube.com link for an item, or empty if the kind is unknown or the id malformed.
         * @param Kind "song"/"video"/"track", "playlist", "album"/"single", "artist".
         * @param Id The item's id (videoId, playlistId, album browseId, channel id).
         */
        static QString ShareUrlFor(const QString& Kind, const QString& Id);

        QVariantList GetEditablePlaylists() const { return EditablePlaylists; }
        QVariantList GetDownloads() const { return Downloads; }
        int GetDownloadsRevision() const { return DownloadsRevision; }
        QVariantList GetDownloadQueue() const { return DownloadQueue; }
        QVariantMap GetDownloadSummary() const { return DownloadSummaryMap; }
        int GetDownloadActivity() const { return DownloadActivity; }

        // --- Queue ---
        /**
         * @brief Puts tracks (model maps) after the current one (`bNext`) or at the end of the queue.
         * @param Tracks Track maps; rows with a malformed videoId are dropped.
         * @param bNext True for "Play next", false for "Add to queue".
         */
        Q_INVOKABLE void queueTracks(const QVariantList& Tracks, bool bNext);
        /**
         * @brief Loads an album or playlist and queues all its tracks (one engine request).
         * @param Kind "album"/"single" (Id = browse id) or "playlist" (Id = playlist id).
         */
        Q_INVOKABLE void queueCollection(const QString& Kind, const QString& Id, bool bNext);

        // --- Playlists ---
        /** @brief Adds videos to a playlist the user owns. Toasts "Added to <title>" or the error. */
        Q_INVOKABLE void addToPlaylist(const QString& PlaylistId, const QString& PlaylistTitle, const QStringList& VideoIds);
        /**
         * @brief Which of VideoIds the local library already has in that playlist (the picker asks
         *        before adding a duplicate). Answers from the synced copy, so no request is made.
         * @note A playlist whose tracks aren't all synced yet can miss a duplicate; it never
         *       reports one that isn't there.
         * @return The ids already present, in VideoIds order, each once.
         */
        Q_INVOKABLE QStringList playlistDuplicates(const QString& PlaylistId, const QStringList& VideoIds) const;
        /** @brief The pure part of playlistDuplicates (public for tests). */
        static QStringList FindDuplicates(const LibrarySnapshot& Library, const QString& PlaylistId, const QStringList& VideoIds);
        /** @brief Creates a private playlist and adds the videos to it. */
        Q_INVOKABLE void createPlaylistWith(const QString& Title, const QStringList& VideoIds);

        // --- Downloads ---
        /** @brief True if VideoId is an offline download (cached set; read downloadsRevision in bindings). */
        Q_INVOKABLE bool isDownloaded(const QString& VideoId) const { return DownloadedIds.contains(VideoId); }
        /**
         * @brief Queues a track for download (again, if it failed), or removes or cancels its download.
         * @param Track The track map (title, artists and cover go into the sealed inventory, ADR-0354).
         * @param bDownloaded True to download, false to remove the download.
         */
        Q_INVOKABLE void setDownloaded(const QVariantMap& Track, bool bDownloaded);
        /**
         * @brief Where a track's download stands, for the ring in a row (read downloadActivity in bindings).
         * @return {state: "queued"|"downloading"|"downloaded"|"failed", progress: 0..1, error}, or an
         *         empty map if the track is no download.
         */
        Q_INVOKABLE QVariantMap downloadStatus(const QString& VideoId) const;
        /** @brief Queues every failed download again. */
        Q_INVOKABLE void retryDownloads();
        /** @brief Drops everything queued or running; finished downloads stay. */
        Q_INVOKABLE void cancelDownloads();
        /** @brief Deletes every download from this device and cancels the rest. */
        Q_INVOKABLE void removeAllDownloads();
        /** @brief Re-reads the downloads from the engine's cache inventory. */
        Q_INVOKABLE void refreshDownloads();

        // --- Share ---
        /** @brief ShareUrlFor() for QML. */
        Q_INVOKABLE QString shareUrl(const QString& Kind, const QString& Id) const { return ShareUrlFor(Kind, Id); }
        /** @brief Copies ShareUrlFor(Kind, Id) to the clipboard. @return False (and nothing copied) if the id is malformed. */
        Q_INVOKABLE bool copyShareLink(const QString& Kind, const QString& Id);

        /** @brief Test seam: replaces the engine's playlist listing. */
        void SetPlaylistsForTests(QVariantList Playlists);

    signals:
        void playlistsChanged();
        void downloadsChanged();
        void downloadQueueChanged();
        void downloadActivityChanged();
        /** A confirmation or an error for the shell's toast area. */
        void toast(const QString& message);

    private:
        /** One track's download changed (GUI thread); nullopt = many. */
        void OnDownloadItem(const std::optional<DownloadItem>& Item);
        /** Rebuilds DownloadQueue and DownloadSummaryMap. */
        void RefreshDownloadQueue();
        /** Rebuilds EditablePlaylists from the library snapshot (GUI thread). */
        void RefreshPlaylists();
        /** Turns an engine failure into a toast ("Sign in to ..." for NotSignedIn). */
        void ToastError(const QString& What, int Code, const QString& Message);

        Engine* EngineRef = nullptr;
        QVariantList EditablePlaylists;
        QVariantList Downloads;
        QSet<QString> DownloadedIds;
        QVariantList DownloadQueue;
        QVariantMap DownloadSummaryMap;
        /** Downloads asked for one by one here (id → title): each gets a toast when it ends. */
        QHash<QString, QString> Announce;
        /** Re-reads the lists once after a burst of item events. */
        QTimer DownloadsTimer;
        int DownloadActivity = 0;
        /** "state id" of the last item event, to tell a state change from new bytes. */
        QString LastItem;
        int DownloadsRevision = 0;
        std::vector<EventSubscription> Subscriptions;
    };
} // namespace unsignedhx
