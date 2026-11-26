#pragma once
#include <functional>
#include <optional>

#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include "app/Public/Models/VariantListModel.h"
#include "engine/Public/Core/EventBus.h"
#include "engine/Public/Core/Result.h"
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
     * title, strapline, moreBrowseId, cards[], tracks[].
     */
    class ShelfPageModel : public VariantListModel {
        Q_OBJECT
        QML_ELEMENT
        Q_PROPERTY(QString browseId READ GetBrowseId WRITE SetBrowseId NOTIFY sourceChanged)
        /** Opaque params for the browse (mood/genre pages: a card's browseParams). */
        Q_PROPERTY(QString browseParams READ GetBrowseParams WRITE SetBrowseParams NOTIFY sourceChanged)
        Q_PROPERTY(bool loading READ IsLoading NOTIFY loadingChanged)
        Q_PROPERTY(QString error READ GetError NOTIFY loadingChanged)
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

        explicit ShelfPageModel(QObject* Parent = nullptr);

        QString GetBrowseId() const { return BrowseId; }
        void SetBrowseId(const QString& Value);
        QString GetBrowseParams() const { return ChipParams; }
        void SetBrowseParams(const QString& Value);
        bool IsLoading() const { return bLoading; }
        QString GetError() const { return Error; }
        QString GetTitle() const { return Title; }
        QVariantList GetChips() const { return Chips; }
        QVariantMap GetTopResult() const { return TopResult; }

        /** @brief Runs a YouTube Music search (chipParams from `chips` filters it). */
        Q_INVOKABLE void search(const QString& Query, const QString& ChipParams = {});
        Q_INVOKABLE void reload();

        bool canFetchMore(const QModelIndex& Parent) const override;
        void fetchMore(const QModelIndex& Parent) override;

        void SetLoader(LoaderFn InLoader) { Loader = std::move(InLoader); }

    signals:
        void sourceChanged();
        void loadingChanged();
        void pageChanged();

    private:
        void Load(const QString& Continuation);
        LoaderFn DefaultLoader();

        QString BrowseId;
        QString Query;
        QString ChipParams;
        bool bSearch = false;
        bool bLoading = false;
        QString Error;
        QString Title;
        QVariantList Chips;
        QVariantMap TopResult;
        QString ContinuationToken;
        int Generation = 0;
        LoaderFn Loader;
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
     * @brief The user's library for the Library page (plan 6.2.3 Playlists).
     *
     * `section`: "playlists" (with liked songs first), "albums", "artists" or "subscriptions".
     * Rows are cards (title, subtitle, thumbnail, browseId/playlistId, kind). Re-reads on
     * LibraryUpdated, so a sync shows up live.
     */
    class LibraryModel : public VariantListModel {
        Q_OBJECT
        QML_ELEMENT
        Q_PROPERTY(QString section READ GetSection WRITE SetSection NOTIFY sectionChanged)

    public:
        explicit LibraryModel(QObject* Parent = nullptr);

        QString GetSection() const { return Section; }
        void SetSection(const QString& Value);
        /** @brief Shows a snapshot (GUI thread). Public for tests. */
        void Show(const LibrarySnapshot& Library);

    signals:
        void sectionChanged();

    private:
        void Refresh();
        Engine* EngineRef = nullptr;
        QString Section = QStringLiteral("playlists");
        std::vector<EventSubscription> Subscriptions;
    };
} // namespace unsignedhx
