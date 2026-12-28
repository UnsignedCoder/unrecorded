#pragma once
#include <functional>
#include <memory>
#include <optional>

#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include "app/Public/Models/VariantListModel.h"
#include "engine/Public/Cache/PageCache.h"
#include "engine/Public/Core/EventBus.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    class Engine;
    class QueueModel;
    struct LibrarySnapshot;

    /** @brief Role keys of a track row (Convert::ToVariant(Track) plus `playable`). */
    QStringList TrackRoleKeys();

    /**
     * @brief Tracks of a playlist, album or liked songs (plan 6.2.3 TrackList).
     *
     * Set `kind` ("playlist", "album" or "liked") and `sourceId`, and it loads. Header fields
     * (title, subtitle, thumbnail, owned) come along for the page header. `playAt(i)` replaces
     * the queue with these tracks.
     *
     * @note The loader is injectable for tests; by default it calls the Engine.
     */
    class TrackListModel : public VariantListModel {
        Q_OBJECT
        QML_ELEMENT
        Q_PROPERTY(QString kind READ GetKind WRITE SetKind NOTIFY sourceChanged)
        Q_PROPERTY(QString sourceId READ GetSourceId WRITE SetSourceId NOTIFY sourceChanged)
        Q_PROPERTY(bool loading READ IsLoading NOTIFY loadingChanged)
        Q_PROPERTY(QString error READ GetError NOTIFY loadingChanged)
        Q_PROPERTY(QVariantMap header READ GetHeader NOTIFY headerChanged)

    public:
        /** Header + tracks of a page. */
        struct Loaded {
            QVariantMap Header;
            std::vector<Track> Tracks;
        };
        using LoaderFn = std::function<void(const QString& Kind, const QString& Id, std::function<void(Result<Loaded>)> Done)>;

        explicit TrackListModel(QObject* Parent = nullptr);

        QString GetKind() const { return Kind; }
        void SetKind(const QString& Value);
        QString GetSourceId() const { return SourceId; }
        void SetSourceId(const QString& Value);
        bool IsLoading() const { return bLoading; }
        QString GetError() const { return Error; }
        QVariantMap GetHeader() const { return Header; }

        /** @brief Loads again. */
        Q_INVOKABLE void reload();
        /** @brief Plays the tracks starting at Index. */
        Q_INVOKABLE void playAt(int Index);
        /** @brief Plays all tracks shuffled. */
        Q_INVOKABLE void shuffleAll();

        /** @brief Replaces the loader (tests). */
        void SetLoader(LoaderFn InLoader) { Loader = std::move(InLoader); }
        /** @brief Shows tracks directly (tests, search results). */
        void SetTracks(const std::vector<Track>& Tracks, QVariantMap InHeader = {});

    signals:
        void sourceChanged();
        void loadingChanged();
        void headerChanged();

    private:
        LoaderFn DefaultLoader();
        QString Kind;
        QString SourceId;
        bool bLoading = false;
        QString Error;
        QVariantMap Header;
        /** Ignores replies from an older load (the source changed while loading). */
        int Generation = 0;
        LoaderFn Loader;
    };

    /**
     * @brief Shelves of a browse page or of search results (plan 6.2.3 Shelf + SearchResults).
     *
     * Browse mode: set `browseId` (FEmusic_home, FEmusic_explore, ...); more shelves load
     * through `canFetchMore`/`fetchMore` (continuation token). Search mode: call
     * `search(query, chipParams)`; the top result is in `topResult`. Each row is a shelf:
     * title, strapline, moreBrowseId, cards[], tracks[], plus `items`: a child list model of the
     * shelf's cards (or tracks) whose rows are {key, entry}, so a carousel can animate its own
     * changes.
     *
     * **Stale-while-revalidate (ADR-0182).** A browse page opens from what was last seen: this
     * session's copy (every loaded shelf, continuations included, and the scroll position) or,
     * after a restart, the engine's per-identity page cache (first page). Nothing loads visibly.
     * If that copy is older than `freshForMs` (3 minutes), the page is fetched again in the
     * background through the engine's rate-limited path, and the answer is applied as a keyed
     * diff (shelves by title + "More" target, cards by their target id, tracks by video id):
     * shelves and cards move, appear and vanish (beginMoveRows / beginInsertRows /
     * beginRemoveRows + dataChanged), never a reset of a page already on screen. Skeletons show
     * only for a page that was never seen as this identity.
     *
     * @note Every engine call is injectable (SetLoader, SetCacheLookup, SetClock) for tests.
     * @see docs/ui/QT_UI.md (Cached pages and animated refreshes)
     */
    class ShelfPageModel : public VariantListModel {
        Q_OBJECT
        QML_ELEMENT
        Q_PROPERTY(QString browseId READ GetBrowseId WRITE SetBrowseId NOTIFY sourceChanged)
        /** Opaque params for the browse (mood/genre pages: a card's browseParams). */
        Q_PROPERTY(QString browseParams READ GetBrowseParams WRITE SetBrowseParams NOTIFY sourceChanged)
        /** A request is in flight (the first page, a refresh or a continuation). */
        Q_PROPERTY(bool loading READ IsLoading NOTIFY loadingChanged)
        Q_PROPERTY(QString error READ GetError NOTIFY loadingChanged)
        /** The shown shelves came from a cache and a background refresh is running. */
        Q_PROPERTY(bool refreshing READ IsRefreshing NOTIFY loadingChanged)
        /** The shelves on screen are about to be replaced by another page (a Home chip): dim them. */
        Q_PROPERTY(bool replacing READ IsReplacing NOTIFY loadingChanged)
        /** A continuation (more shelves) is loading. */
        Q_PROPERTY(bool loadingMore READ IsLoadingMore NOTIFY loadingChanged)
        /** What is shown came from a cache (memory or disk), not from this page's own request. */
        Q_PROPERTY(bool fromCache READ IsFromCache NOTIFY loadingChanged)
        /** Where the page was scrolled when it was last left (0 = top); see saveScroll(). */
        Q_PROPERTY(qreal savedScroll READ GetSavedScroll NOTIFY pageChanged)
        Q_PROPERTY(QString title READ GetTitle NOTIFY pageChanged)
        /** [{label, params}] filter chips (moods on home, Songs/Albums/... in search). */
        Q_PROPERTY(QVariantList chips READ GetChips NOTIFY pageChanged)
        /** Search: the highlighted top result card (empty map if none). */
        Q_PROPERTY(QVariantMap topResult READ GetTopResult NOTIFY pageChanged)

    public:
        /** One page fetch: the page, plus a top result for search. */
        struct Loaded {
            ShelfPage Page;
            std::optional<Card> TopResult;
        };
        /** Loads a page: (browseId or query, chip params, continuation token) → page. */
        using LoaderFn = std::function<void(const QString& Key, const QString& Chip, const QString& Continuation, bool bSearch,
                                            std::function<void(Result<Loaded>)> Done)>;
        /** The engine's cached first page for (browseId, params), or nullopt. Synchronous. */
        using CacheLookupFn = std::function<std::optional<CachedShelfPage>(const QString& BrowseId, const QString& Params)>;
        /** Wall clock in ms since the epoch (tests move it). */
        using ClockFn = std::function<qint64()>;

        /** A cached copy younger than this is shown without asking the network again (CONTRIBUTING.md rule 6). */
        static constexpr qint64 DefaultFreshForMs = 3 * 60 * 1000;
        /** Pages this session keeps in memory (least recently opened go first). */
        static constexpr int MaxMemoryPages = 16;

        explicit ShelfPageModel(QObject* Parent = nullptr);
        ~ShelfPageModel() override;

        QString GetBrowseId() const { return BrowseId; }
        void SetBrowseId(const QString& Value);
        QString GetBrowseParams() const { return ChipParams; }
        void SetBrowseParams(const QString& Value);
        bool IsLoading() const { return bLoading; }
        QString GetError() const { return Error; }
        bool IsRefreshing() const { return bLoading && bRefresh && !bReplacing; }
        bool IsReplacing() const { return bLoading && bReplacing; }
        bool IsFromCache() const { return bFromCache; }
        bool IsLoadingMore() const { return bLoading && bLoadingMore; }
        qreal GetSavedScroll() const { return SavedScroll; }
        QString GetTitle() const { return Title; }
        QVariantList GetChips() const { return Chips; }
        QVariantMap GetTopResult() const { return TopResult; }

        /** @brief Runs a YouTube Music search (chipParams from `chips` filters it). */
        Q_INVOKABLE void search(const QString& Query, const QString& ChipParams = {});
        /** @brief Fetches the page again now (Retry, F5), keeping what is shown until the answer arrives. */
        Q_INVOKABLE void reload();
        /** @brief Remembers where the page is scrolled, for the next time it opens (browse pages only). */
        Q_INVOKABLE void saveScroll(qreal ContentY);
        /** @brief The child model of shelf Row (its cards, or its tracks): rows {key, entry}. */
        Q_INVOKABLE QObject* itemsAt(int Row) const;

        bool canFetchMore(const QModelIndex& Parent) const override;
        void fetchMore(const QModelIndex& Parent) override;

        void SetLoader(LoaderFn InLoader) { Loader = std::move(InLoader); }
        void SetCacheLookup(CacheLookupFn InLookup) { CacheLookup = std::move(InLookup); }
        void SetClock(ClockFn InClock) { Clock = std::move(InClock); }
        void SetFreshForMs(qint64 Ms) { FreshForMs = Ms; }

        /** @brief The diff key of a shelf row (title + "More" target). Public for tests. */
        static QString ShelfKey(const QVariantMap& Shelf);
        /** @brief The diff key of a card or track map (its target id). Public for tests. */
        static QString ItemKey(const QVariantMap& Item);
        /**
         * @brief Whether two artwork URLs are the same picture (ADR-0188, ADR-0213): equal; on
         *        `*.ytimg.com` the same path (YouTube signs those per fetch); on Google's image
         *        hosts the same path but for the size option. `ArtworkIdentity::Same`. Public for tests.
         */
        static bool SameArtwork(const QString& A, const QString& B);
        /**
         * @brief Gives the cards and songs of Shelves (rows as ShelfPageModel and ArtistPageModel
         *        hold them: `cards`, `tracks`) the artwork URL Shown had for the same item when it
         *        is the same picture, so an identical refresh compares equal (ADR-0188, ADR-0213).
         */
        static void KeepShownArtwork(const QList<QVariantMap>& Shown, QList<QVariantMap>& Shelves);
        /** @brief True if (browseId, params) would open without loading (memory or the engine's page cache). */
        static bool HasCached(const QString& BrowseId, const QString& Params);
        /** @brief Forgets this session's in-memory pages (tests; an identity change does it by itself). */
        static void ClearMemory();

    signals:
        void sourceChanged();
        void loadingChanged();
        void pageChanged();

    protected:
        /** @brief A first page was shown (from a cache or the network): subclasses read extra fields (charts countries). */
        virtual void OnPageShown(const ShelfPage& Page) { (void)Page; }

    private:
        /** Opens the browse page: cache first, then a background refresh if stale. */
        void Open();
        void Load(const QString& Continuation);
        LoaderFn DefaultLoader();
        /** Converts shelves to rows (with their item models) and applies them as a diff, or a reset when nothing is shown. */
        void ApplyShelves(QList<QVariantMap> Shelves, bool bAnimate);
        /** Appends continuation shelves (skipping ones already shown). */
        void AppendShelves(QList<QVariantMap> Shelves);
        /**
         * A refresh's cards and songs keep the artwork URL already shown when it is the same
         * picture under a freshly signed URL (SameArtwork), so an identical refresh compares equal:
         * no dataChanged, no image reload, no new download (ADR-0188).
         */
        void KeepShownArtwork(QList<QVariantMap>& Shelves) const;
        /** The item model for a shelf row, reusing Reuse if given. */
        VariantListModel* ItemsFor(const QVariantMap& Shelf, VariantListModel* Reuse);
        /** Saves what is shown into the session memory; with a stamp, also when it was fetched and the engine cache's SavedAtMs. */
        void Remember(qint64 FetchedAtMs = -1, qint64 EngineSavedAtMs = -1);
        QString CacheKey() const;

        QString BrowseId;
        QString Query;
        QString ChipParams;
        bool bSearch = false;
        bool bLoading = false;
        /** The request in flight refreshes rows that are already shown. */
        bool bRefresh = false;
        /** The request in flight will replace shown rows of another page (Home chip). */
        bool bReplacing = false;
        bool bFromCache = false;
        QString Error;
        QString Title;
        QVariantList Chips;
        /** The search query Chips came from (kept while filtering that query). */
        QString ChipsQuery;
        QVariantMap TopResult;
        QString ContinuationToken;
        /** Rows past the first page (continuations), so a refresh keeps them. */
        int FirstPageRows = 0;
        qreal SavedScroll = 0;
        qint64 FreshForMs = DefaultFreshForMs;
        int Generation = 0;
        /** The request in flight is a continuation. */
        bool bLoadingMore = false;
        LoaderFn Loader;
        CacheLookupFn CacheLookup;
        ClockFn Clock;
    };

    /**
     * @brief The play queue for the queue panel and Up next (plan 6.2.3 Queue).
     *
     * Rows: track keys plus itemId, userAdded, source, current. Refreshes on QueueChanged and on
     * track changes. Edits go straight to the thread-safe QueueModel.
     */
    class QueueListModel : public VariantListModel {
        Q_OBJECT
        QML_ELEMENT
        Q_PROPERTY(int currentIndex READ GetCurrentIndex NOTIFY refreshed)
        Q_PROPERTY(bool shuffle READ IsShuffled WRITE setShuffle NOTIFY refreshed)
        /** "off", "all", "one". */
        Q_PROPERTY(QString repeat READ GetRepeat WRITE setRepeat NOTIFY refreshed)
        /** "Playing from <context>". */
        Q_PROPERTY(QString contextTitle READ GetContextTitle NOTIFY refreshed)

    public:
        explicit QueueListModel(QObject* Parent = nullptr);
        /** @brief Test constructor: a queue and (optionally) an event bus, no engine. */
        QueueListModel(QueueModel* InQueue, EventBus* InBus, QObject* Parent = nullptr);

        int GetCurrentIndex() const { return CurrentIndex; }
        bool IsShuffled() const;
        QString GetRepeat() const;
        QString GetContextTitle() const { return ContextTitle; }

        Q_INVOKABLE void playIndex(int Index);
        Q_INVOKABLE void remove(int Index);
        Q_INVOKABLE void move(int From, int To);
        Q_INVOKABLE void clearUpcoming();
        Q_INVOKABLE void setShuffle(bool bEnabled);
        Q_INVOKABLE void setRepeat(const QString& Mode);
        /** @brief Adds tracks (maps) after the current one, or at the end. */
        Q_INVOKABLE void playNext(const QVariantList& Tracks);
        Q_INVOKABLE void addToQueue(const QVariantList& Tracks);
        /** @brief Re-reads the queue (GUI thread). */
        Q_INVOKABLE void refresh();

    signals:
        void refreshed();

    private:
        void Subscribe(EventBus& Bus);
        QueueModel* Queue = nullptr;
        Engine* EngineRef = nullptr;
        int CurrentIndex = -1;
        QString ContextTitle;
        std::uint64_t SeenRevision = ~0ull;
        std::vector<EventSubscription> Subscriptions;
    };

    /**
     * @brief The user's library for the Library page and library-scope search (plans 6.2.3, 7.6, 7.9.3).
     *
     * `section`: "playlists" (liked songs first), "songs" (every library track once, liked
     * songs first), "albums", "artists", "subscriptions", or "all" (playlists + albums +
     * artists cards, for library-scope search). Card sections have card rows (title, subtitle,
     * thumbnail, browseId/playlistId, kind); "songs" has track rows (TrackRoleKeys()).
     *
     * `filter` narrows the rows instantly: songs through the engine's SearchEngine
     * (Engine::SearchLibrary, relevance order), cards with the same tokeniser (every query
     * token must prefix a token of the title or subtitle; case and diacritics folded). `sort`
     * is "default" (YTM order, or relevance while filtering), "title", "titleDesc", "artist",
     * "album" or "year". Re-reads on LibraryUpdated, so a sync shows up live.
     *
     * @note The song search is injectable (SetSongSearch), so tests run on synthetic libraries.
     */
    class LibraryModel : public VariantListModel {
        Q_OBJECT
        QML_ELEMENT
        Q_PROPERTY(QString section READ GetSection WRITE SetSection NOTIFY sectionChanged)
        /** Instant local filter (empty = everything). */
        Q_PROPERTY(QString filter READ GetFilter WRITE SetFilter NOTIFY filterChanged)
        /** Sort key (see the class doc). */
        Q_PROPERTY(QString sort READ GetSort WRITE SetSort NOTIFY sortChanged)
        /** Rows in this section before filtering (tells "no matches" from "empty library"). */
        Q_PROPERTY(int totalCount READ GetTotalCount NOTIFY countChanged)

    public:
        /** Library-wide song search: query → hits in relevance order. */
        using SongSearchFn = std::function<std::vector<LibraryHit>(const std::string& Query)>;

        explicit LibraryModel(QObject* Parent = nullptr);

        QString GetSection() const { return Section; }
        void SetSection(const QString& Value);
        QString GetFilter() const { return Filter; }
        void SetFilter(const QString& Value);
        QString GetSort() const { return Sort; }
        void SetSort(const QString& Value);
        int GetTotalCount() const { return TotalCount; }
        /** @brief Shows a snapshot (GUI thread). Public for tests. */
        void Show(const LibrarySnapshot& Library);
        /** @brief Replaces the song search (tests). By default it is Engine::SearchLibrary. */
        void SetSongSearch(SongSearchFn InSearch) { SongSearch = std::move(InSearch); }
        /**
         * @brief Shows every LibraryUpdated published on Bus (the engine's bus by default; a test
         *        bus in tests). A mutation's local edit and a sync both arrive this way.
         */
        void SubscribeTo(EventBus& Bus);

        /** @brief Songs section: plays the visible rows, starting at Index. */
        Q_INVOKABLE void playAt(int Index);
        /** @brief Songs section: plays the visible rows shuffled. */
        Q_INVOKABLE void shuffleAll();

    signals:
        void sectionChanged();
        void filterChanged();
        void sortChanged();

    private:
        void Refresh();
        /** Rebuilds the rows from Snapshot, Section, Filter and Sort. */
        void Rebuild(bool bAnimate = false);
        Engine* EngineRef = nullptr;
        QString Section = QStringLiteral("playlists");
        QString Filter;
        QString Sort = QStringLiteral("default");
        int TotalCount = 0;
        /** The library shown (the engine's snapshot, or a test copy). */
        std::shared_ptr<const LibrarySnapshot> Snapshot;
        SongSearchFn SongSearch;
        std::vector<EventSubscription> Subscriptions;
    };
} // namespace unsignedhx
