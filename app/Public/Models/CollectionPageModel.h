#pragma once
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include "app/Public/Models/CollectionStore.h"
#include "app/Public/Models/VariantListModel.h"
#include "engine/Public/Core/EventBus.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    /**
     * @brief The playlist and album page (plan 7.7, 7.8): header, tracks, in-playlist search,
     *        owner edits, offline download and radio.
     *
     * Set `kind` ("playlist", "album" or "liked") and `sourceId`, and it loads through the
     * shared CollectionStore: the first batch shows at once and the rest of the playlist
     * streams in behind it (`loadingAll`, `loadedCount` of `expectedCount`), see ADR-0037.
     * Rows are the **visible** tracks: all of them, or the ones matching `filter`. Each row
     * carries `sourceIndex` (its position in the full list) and `downloaded`.
     *
     * Rows are not materialised: `data()` reads the track it needs, so appending a batch of a
     * 5000-track playlist is one `beginInsertRows` and no per-row work on the GUI thread.
     *
     * **In-playlist search (7.7.2, the headline feature).** Typing in `filter` narrows the list
     * instantly, with no network:
     * - a playlist that's in the synced library goes through the engine SearchEngine
     *   (`Engine::SearchLibrary(query, playlistId)`: typo-tolerant, diacritic-folded);
     *   `filterSource` is "library";
     * - anything else (an album, a public playlist) uses a local token filter over title,
     *   artists and album, also diacritic- and case-folded; `filterSource` is "page".
     * Matches keep playlist order, and batches that arrive while a filter is active are
     * filtered as they land. Playing a filtered row plays the whole list from that track.
     *
     * **Play and shuffle while loading** use what's loaded; the queue then grows with every
     * later batch (CollectionStore::FollowQueue → QueueModel::ExtendContext). A download asked
     * for while loading also covers the later batches.
     *
     * **Owner edits (7.7.3)** exist only when `header.owned` is true (the parser saw the
     * editable header, which YTM sends only to the owner). Each edit applies to the rows at
     * once and goes to `Engine::EditPlaylist`; a failure reloads the playlist and reports
     * through `toast`. Reordering is refused while a filter is active (row positions would be
     * ambiguous).
     *
     * @note Every engine call is injectable (SetLoader, SetStore, SetLocalSearch, SetMutator,
     *       SetDownloader) so tests run with no engine, no network and no account.
     * @see docs/ui/QT_UI.md (Playlist, album and artist pages; Full playlists)
     */
    class CollectionPageModel : public VariantListModel {
        Q_OBJECT
        QML_ELEMENT
        Q_PROPERTY(QString kind READ GetKind WRITE SetKind NOTIFY sourceChanged)
        Q_PROPERTY(QString sourceId READ GetSourceId WRITE SetSourceId NOTIFY sourceChanged)
        /** The first batch is on its way (nothing to show yet). */
        Q_PROPERTY(bool loading READ IsLoading NOTIFY loadingChanged)
        Q_PROPERTY(QString error READ GetError NOTIFY loadingChanged)
        /** Later batches are being fetched in the background. */
        Q_PROPERTY(bool loadingAll READ IsLoadingAll NOTIFY loadingChanged)
        /** Every track of the list is loaded. */
        Q_PROPERTY(bool complete READ IsComplete NOTIFY loadingChanged)
        /** A later batch failed: what's loaded stays; `retryLoadAll()` resumes. */
        Q_PROPERTY(QString loadAllError READ GetLoadAllError NOTIFY loadingChanged)
        /** Tracks loaded so far. */
        Q_PROPERTY(int loadedCount READ GetTotalCount NOTIFY loadingChanged)
        /** Tracks YTM says the list has (header count; the loaded count when it gave none). */
        Q_PROPERTY(int expectedCount READ GetExpectedCount NOTIFY loadingChanged)
        /** title, typeLabel, owner, ownerId, artists, artistsText, year, trackCount, durationLabel, description, thumbnail, playlistId, privacy, owned, explicit, moreShelves. */
        Q_PROPERTY(QVariantMap header READ GetHeader NOTIFY headerChanged)
        /** In-playlist search text. Empty shows every track. */
        Q_PROPERTY(QString filter READ GetFilter WRITE SetFilter NOTIFY filterChanged)
        /** "library" (engine SearchEngine) or "page" (local filter) for the active filter. */
        Q_PROPERTY(QString filterSource READ GetFilterSource NOTIFY filterChanged)
        /** Tracks in the full list (count is the visible rows). */
        Q_PROPERTY(int totalCount READ GetTotalCount NOTIFY loadingChanged)
        /** Owner edits are allowed (owned and signed in). */
        Q_PROPERTY(bool editable READ IsEditable NOTIFY headerChanged)
        /** Tracks of the full list pinned for offline use. */
        Q_PROPERTY(int downloadedCount READ GetDownloadedCount NOTIFY downloadsChanged)
        /** A download of this list is queued or running. */
        Q_PROPERTY(bool downloading READ IsDownloading NOTIFY downloadsChanged)

    public:
        /** Header + tracks of a page (+ the token for the rest). */
        using Loaded = CollectionLoaded;
        /** Loads a page: (kind, id) → header + tracks. */
        using LoaderFn = CollectionStore::LoaderFn;
        /** Library search in one playlist: positions of the hits, or nullopt if the playlist isn't in the library. */
        using LocalSearchFn = std::function<std::optional<std::vector<LibraryHit>>(const QString& Query, const QString& PlaylistId)>;
        /** Sends playlist edits; Done may run on any thread. */
        using MutatorFn = std::function<void(const QString& PlaylistId, std::vector<PlaylistEdit> Edits, std::function<void(Result<void>)> Done)>;
        /** Offline download hooks. */
        struct Downloader {
            std::function<void(const std::vector<DownloadTrack>& Tracks)> Download;
            /** Unpins the tracks; Done runs once the removal has landed, on any thread. */
            std::function<void(const std::vector<std::string>& VideoIds, std::function<void(Result<void>)> Done)> Remove;
            std::function<bool(const std::string& VideoId)> IsDownloaded;
            std::function<bool(const std::string& VideoId)> IsPending;
        };

        explicit CollectionPageModel(QObject* Parent = nullptr);
        ~CollectionPageModel() override;

        int rowCount(const QModelIndex& Parent = {}) const override;
        QVariant data(const QModelIndex& Index, int Role) const override;
        /** @brief Visible row Row as a map (built on demand). */
        QVariantMap get(int Row) const override;
        /** @brief Every visible row as maps (built on demand; avoid on big lists). */
        QVariantList rows() const override;

        QString GetKind() const { return Kind; }
        void SetKind(const QString& Value);
        QString GetSourceId() const { return SourceId; }
        void SetSourceId(const QString& Value);
        bool IsLoading() const;
        QString GetError() const;
        bool IsLoadingAll() const;
        bool IsComplete() const;
        QString GetLoadAllError() const;
        int GetExpectedCount() const;
        QVariantMap GetHeader() const;
        QString GetFilter() const { return Filter; }
        void SetFilter(const QString& Value);
        QString GetFilterSource() const { return FilterSource; }
        int GetTotalCount() const;
        bool IsEditable() const;
        int GetDownloadedCount() const { return DownloadedCount; }
        bool IsDownloading() const { return bDownloading; }

        // --- Playback ---
        /** @brief Plays the full list starting at visible row Row. */
        Q_INVOKABLE void playAt(int Row);
        /** @brief Plays every track shuffled. */
        Q_INVOKABLE void shuffleAll();
        /** @brief Starts this playlist's or album's radio (RDAMPL + playlist id). */
        Q_INVOKABLE void startRadio();
        /** @brief Loads the whole list again from the network. */
        Q_INVOKABLE void reload();
        /** @brief Resumes the background load after a batch failed. */
        Q_INVOKABLE void retryLoadAll();

        // --- Offline (7.7.1) ---
        /** @brief Downloads and pins every track that isn't yet (and the later batches, if still loading). */
        Q_INVOKABLE void download();
        /** @brief Releases the offline pins of this list. */
        Q_INVOKABLE void removeDownload();

        // --- Owner edits (7.7.3) ---
        /** @brief Renames the playlist. */
        Q_INVOKABLE void rename(const QString& Title);
        /** @brief "PUBLIC", "UNLISTED" or "PRIVATE". */
        Q_INVOKABLE void setPrivacy(const QString& Privacy);
        /** @brief Removes the track at visible row Row. */
        Q_INVOKABLE void removeAt(int Row);
        /**
         * @brief Moves visible row From to To (no filter active): at once in the store (the page
         *        animates it as a move), then one MoveBefore edit by setVideoId through the engine's
         *        rate-limited path. If the edit fails the track moves back (ADR-0212) and a toast
         *        says why; with other edits still in flight the page reloads instead.
         */
        Q_INVOKABLE void move(int From, int To);

        // --- Test seams ---
        /** @brief Loads through a private store with this loader (tests; continuations then come from SetContinuation). */
        void SetLoader(LoaderFn InLoader);
        /** @brief Continuation batches for the private store SetLoader made. */
        void SetContinuation(CollectionStore::ContinuationFn InContinuation);
        /** @brief Uses Store instead of the app-wide one (tests). Not owned. */
        void SetStore(CollectionStore* InStore);
        void SetLocalSearch(LocalSearchFn InSearch) { LocalSearch = std::move(InSearch); }
        void SetMutator(MutatorFn InMutator) { Mutator = std::move(InMutator); }
        /** @brief Owner edits sent and not answered yet. */
        int GetPendingEdits() const { return PendingEdits; }
        void SetDownloader(Downloader InDownloader) { Downloads = std::move(InDownloader); RefreshDownloads(); }
        /** @brief Overrides the signed-in check (tests). */
        void SetSignedInCheck(std::function<bool()> InCheck) { SignedIn = std::move(InCheck); emit headerChanged(); }
        /** @brief Shows a page directly (tests): a complete list in a private store. */
        void Show(QVariantMap InHeader, std::vector<Track> InTracks);
        /** @brief The local (non-library) filter: indices of Tracks matching Query, in order. Public for tests. */
        static std::vector<int> FilterTracks(const std::vector<Track>& Tracks, const QString& Query);
        /** @brief Folds case and diacritics ("Beyoncé" → "beyonce"). Public for tests. */
        static QString Fold(const QString& Text) { return CollectionStore::Fold(Text); }

    signals:
        void sourceChanged();
        void loadingChanged();
        void headerChanged();
        void filterChanged();
        void downloadsChanged();
        /** A non-blocking message (failed edit, download started, ...). */
        void toast(const QString& message);

    private:
        /** The entry shown (null before a load). */
        CollectionStore::Entry* Current() const;
        const std::vector<Track>& AllTracks() const;
        /** Points the page at (Kind, SourceId) in the store and opens it. */
        void Attach();
        /** Stops showing the current key. */
        void Detach();
        /** Connects to a store's signals (once per store). */
        void ConnectStore(CollectionStore* InStore);
        /** The private store SetLoader/Show use. */
        CollectionStore& OwnStore();
        /** Rebuilds the visible rows from the tracks and Filter: one reset, or with bAnimate a keyed diff (ADR-0180). */
        void Rebuild(bool bAnimate = false);
        /** Replaces Visible by NewVisible, as a diff of removes, moves and inserts when bAnimate and rows are shown. */
        void ApplyVisible(std::vector<int> NewVisible, bool bAnimate);
        /** A row's diff key: the playlist entry id, else the video id (duplicates are told apart by ListDiff). */
        static QString TrackKey(const Track& T);
        /** What a row shows, hashed (title, artists, art, like, availability, position): a change means dataChanged. */
        static std::size_t RowSignature(const Track& T, int SourceIndex);
        /** Store signals for the shown key. */
        void OnReset(const QString& InKey);
        void OnAppended(const QString& InKey, int From, int Count);
        void OnState(const QString& InKey);
        /** Recounts downloaded tracks and the pending state (coalesced through DownloadsTimer). */
        void RefreshDownloads();
        /** Sends Edits (optimistic rows already applied); reloads on failure. */
        /**
         * Sends owner edits. On failure: Rollback (when given and nothing else is in flight) undoes
         * the optimistic change in place and returns true; otherwise the page reloads.
         */
        void SendEdits(std::vector<PlaylistEdit> Edits, const QString& What, std::function<bool()> Rollback = {});
        /** Moves the track with SetVideoId back to Index (a failed move). @return False if it is gone. */
        bool MoveBack(const std::string& SetVideoId, int Index);
        /** Owner edits sent and not answered yet. */
        int PendingEdits = 0;
        /** Plays the tracks from Index with this page as the context. */
        void PlayFrom(int Index);
        /** The id YTM knows this list by (the "LM" liked list, or the header's playlist id). */
        QString PlaylistIdForSearch() const;
        /** Tokens of the active filter (folded). */
        QStringList FilterTokens() const;

        QString Kind;
        QString SourceId;
        QString Key;
        QString Filter;
        QString FilterSource;
        /** Indices into the entry's tracks, in order. */
        std::vector<int> Visible;
        /** TrackKey of each visible row (the old side of the next diff: the tracks may already be replaced). */
        std::vector<QString> VisibleKeys;
        /** RowSignature of each visible row. */
        std::vector<std::size_t> VisibleSigs;
        int DownloadedCount = 0;
        bool bDownloading = false;
        /** download() was asked for while loading: later batches are queued too. */
        bool bDownloadFollow = false;
        QPointer<CollectionStore> Store;
        std::unique_ptr<CollectionStore> PrivateStore;
        std::vector<CollectionStore*> Connected;
        QTimer DownloadsTimer;
        LocalSearchFn LocalSearch;
        MutatorFn Mutator;
        Downloader Downloads;
        std::function<bool()> SignedIn;
        std::vector<EventSubscription> Subscriptions;
    };
} // namespace unsignedhx
