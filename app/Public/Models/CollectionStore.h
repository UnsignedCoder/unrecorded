#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <QObject>
#include <QString>
#include <QVariantMap>

#include "engine/Public/Core/EventBus.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Model/Models.h"
#include "engine/Public/Queue/QueueModel.h"

namespace unsignedhx {
    struct LibrarySnapshot;

    /** @brief What a collection loader hands back: the header, the first tracks and the token for the rest. */
    struct CollectionLoaded {
        /** Page header (title, owner, trackCount, durationLabel, playlistId, owned, ...). */
        QVariantMap Header;
        /** The first batch (a playlist) or every track (an album). */
        std::vector<Track> Tracks;
        /** More tracks to fetch; empty when Tracks is the whole list. */
        std::string ContinuationToken;
        /** A local copy's source (LibraryLookupFn): "library" (the synced library) or "disk" (the engine's detail page cache). */
        QString Origin = QStringLiteral("library");
        /** When a local copy was fetched (ms since the epoch; 0 = unknown, refresh at once). */
        std::int64_t FetchedAtMs = 0;
    };

    /** @brief One later batch of a playlist's tracks. */
    struct CollectionBatch {
        /** The batch's tracks, in playlist order. */
        std::vector<Track> Tracks;
        /** The next batch; empty when this was the last one. */
        std::string ContinuationToken;
    };

    /**
     * @brief Full track lists of playlists and albums, shared by every page that shows them
     *        (plan 7.7, ADR-0037).
     *
     * Opening a collection shows what's known at once and completes it in the background:
     * 1. **Memory:** a list loaded earlier this session is shown instantly.
     * 2. **Synced library or disk:** a playlist in the library snapshot, or an album the engine
 *    kept from an earlier session (`Engine::GetCachedAlbum`, ADR-0211), is shown instantly,
 *    complete. A disk copy younger than DiskFreshForMs isn't refreshed at all.
     * 3. **Network:** otherwise the first batch (about 100 tracks) is shown as soon as it
     *    arrives, then every remaining continuation is fetched **one after another** (each
     *    through the engine's RateLimiter, never in parallel) and appended as it lands.
     *
     * A list shown from memory or the library is refreshed in the background with one request
     * (the first batch): if the track count and the first tracks still match, nothing else is
     * fetched; otherwise the full list is fetched into a staging copy and swapped in at the end,
     * so the visible list never jumps mid-load. Refreshes are spaced by RefreshIntervalMs.
     *
     * The fetch belongs to the store, not to a page, so leaving a playlist and coming back
     * mid-load continues where it was, and a queue started early keeps growing (FollowQueue).
     *
     * Track text is case- and diacritic-folded for the in-playlist filter on the engine worker
     * that delivered it, so a 5000-track list costs the GUI thread nothing per row.
     *
     * **Following the library (ADR-0171).** Every library update is compared with the previous
     * one (FollowLibrary). A playlist whose library copy changed in between (a mutation made on
     * another page, a refresh where the server disagreed, a sync that re-fetched it) replaces an
     * open entry's tracks, if that copy is whole and the entry isn't loading. An unchanged copy
     * is never taken over a page that may be fresher.
     *
     * @note GUI thread only. Every engine call is injectable for tests.
     * @see docs/ui/QT_UI.md (Full playlists)
     */
    class CollectionStore : public QObject {
        Q_OBJECT

    public:
        /** Loads (kind, id) → header + first tracks. Done may run on any thread. */
        using LoaderFn = std::function<void(const QString& Kind, const QString& Id, std::function<void(Result<CollectionLoaded>)> Done)>;
        /** Fetches one continuation batch. Done may run on any thread. */
        using ContinuationFn = std::function<void(const std::string& Token, std::function<void(Result<CollectionBatch>)> Done)>;
        /** A complete copy from the synced library (playlists) or the detail page cache (albums), or nullopt. Synchronous. */
        using LibraryLookupFn = std::function<std::optional<CollectionLoaded>(const QString& Kind, const QString& Id)>;
        /** Adds tracks to the playing queue if its context is still (Type, Id). */
        using QueueExtendFn = std::function<bool(QueueContext::Kind Type, const std::string& ContextId, const std::vector<Track>& Tracks)>;

        /** @brief One collection's state. */
        struct Entry {
            /** "playlist", "album" or "liked". */
            QString Kind;
            /** Playlist id or album browse id. */
            QString Id;
            /** The page header; edited in place by owner edits. */
            QVariantMap Header;
            /** Every track loaded so far, in playlist order. */
            std::vector<Track> Tracks;
            /** Folded "title artists album" per track (the in-playlist filter's haystack). */
            std::vector<QString> Folded;
            /** Where Tracks came from: "network", "memory", "library" or "disk". */
            QString Origin;
            /** The first batch is on its way and nothing is shown yet. */
            bool bLoadingFirst = false;
            /** Later batches are being fetched and appended. */
            bool bFetching = false;
            /** A background refresh of a list shown from memory or the library is running. */
            bool bRefreshing = false;
            /** Every track is loaded. */
            bool bComplete = false;
            /** Tracks came from following every continuation (not only a library copy that may be short). */
            bool bFetchedWhole = false;
            /** The first batch failed (nothing to show). */
            QString Error;
            /** A later batch failed: what's loaded stays, Retry resumes from ResumeToken. */
            QString FetchError;
            /** Token to resume from after FetchError. */
            std::string ResumeToken;
            /** Replies tagged with an older generation are ignored. */
            std::uint64_t Generation = 0;
            /** Pages showing this entry (never evicted while above zero). */
            int Refs = 0;
            /** For LRU eviction. */
            std::uint64_t LastUsed = 0;
            /** The header's track count when Tracks was fetched (a refresh compares against it). */
            int SourceCount = -1;
            /** When the last refresh started (ms since epoch); 0 = never. */
            std::int64_t LastRefreshMs = 0;
            /** A refresh's full copy, swapped in when complete. */
            std::vector<Track> Staging;
            /** Folded text of Staging. */
            std::vector<QString> StagingFolded;
        };

        /** A disk copy (an album from an earlier session) younger than this opens without a request (ADR-0182's rule). */
        static constexpr std::int64_t DiskFreshForMs = 3 * 60 * 1000;

        explicit CollectionStore(QObject* Parent = nullptr);
        ~CollectionStore() override;

        /** @brief The app-wide store (parented to the application object). */
        static CollectionStore& Instance();
        /** @brief Store key of a collection ("playlist:PL123", "liked:LM"). */
        static QString KeyOf(const QString& Kind, const QString& Id);

        /** @brief The entry for Key, or null. Pointers stay valid while the entry is retained. */
        Entry* Find(const QString& Key);
        const Entry* Find(const QString& Key) const;

        /**
         * @brief Shows what's known and completes or refreshes it in the background.
         * @return The entry's key.
         */
        QString Open(const QString& Kind, const QString& Id);
        /** @brief Fetches the whole list again from the network (after a failed edit, or Retry of a failed first load). */
        void Reload(const QString& Key);
        /** @brief Resumes fetching after a later batch failed. */
        void Resume(const QString& Key);
        /** @brief Puts a complete list in the store directly (tests, and pages built from data in hand). */
        QString Put(const QString& Kind, const QString& Id, QVariantMap Header, std::vector<Track> Tracks);
        /** @brief Call after editing an entry's Tracks/Folded/Header in place: every page rebuilds. */
        void NotifyReset(const QString& Key);
        /** @brief Call after editing only an entry's Header in place. */
        void NotifyState(const QString& Key);

        /** @brief A page starts showing Key. */
        void Retain(const QString& Key);
        /** @brief A page stops showing Key. */
        void Release(const QString& Key);

        /**
         * @brief The queue was started from Key with its first QueuedCount tracks: later
         *        batches are added to it as they arrive, while its context stays (Type, ContextId).
         */
        void FollowQueue(const QString& Key, QueueContext::Kind Type, const std::string& ContextId, std::size_t QueuedCount);

        /**
         * @brief A new library snapshot is live: entries whose playlist changed in the library
         *        since the last one take over its copy (see the class comment). GUI thread.
         * @return Keys that were replaced.
         */
        QStringList FollowLibrary(std::shared_ptr<const LibrarySnapshot> Next);
        /** @brief Subscribes to the engine's library updates (the app-wide store; tests call FollowLibrary). */
        void AttachToLibraryUpdates(EventBus& Bus);

        /** @brief Folds case and diacritics ("Beyoncé" → "beyonce"). */
        static QString Fold(const QString& Text);
        /** @brief The folded filter haystack of a track (title, artists, album). */
        static QString Haystack(const Track& T);
        /** @brief The page header of an album (network or disk copy). */
        static QVariantMap AlbumHeader(const Album& Value);

        // --- Test seams ---
        void SetLoader(LoaderFn In) { Loader = std::move(In); }
        void SetContinuation(ContinuationFn In) { Continuation = std::move(In); }
        void SetLibraryLookup(LibraryLookupFn In) { LibraryLookup = std::move(In); }
        void SetQueueExtender(QueueExtendFn In) { QueueExtend = std::move(In); }
        /** @brief Minimum time between background refreshes of one collection (0 = always). */
        void SetRefreshIntervalMs(std::int64_t Ms) { RefreshIntervalMs = Ms; }
        /** @brief Memory bounds: unretained entries are evicted oldest first beyond these. */
        void SetLimits(std::size_t InMaxEntries, std::size_t InMaxTracks) { MaxEntries = InMaxEntries; MaxTracks = InMaxTracks; }
        /** @brief Number of entries held. */
        std::size_t Size() const { return Entries.size(); }

    signals:
        /** Key's tracks were replaced (first batch, refresh swap, edit): rebuild. */
        void reset(const QString& key);
        /** Count tracks were appended to Key starting at From. */
        void appended(const QString& key, int from, int count);
        /** Key's loading state or header changed. */
        void stateChanged(const QString& key);

    private:
        static LoaderFn DefaultLoader();
        static ContinuationFn DefaultContinuation();
        static LibraryLookupFn DefaultLibraryLookup();
        static QueueExtendFn DefaultQueueExtender();

        /** Starts loading the first batch (Refresh: compare against what's shown). */
        void FetchFirst(const QString& Key, bool bRefresh);
        /** Chains the next continuation (Staging: into the refresh copy). */
        void FetchNext(const QString& Key, std::uint64_t Generation, const std::string& Token, bool bStaging);
        /** Marks Key complete (fills header fallbacks, swaps a staging copy in). bWhole: every continuation was followed. */
        void Finish(Entry& E, const QString& Key, bool bStaging, bool bWhole);
        /** Adds tracks [From, end) to a following queue. */
        void ExtendQueue(const QString& Key, std::size_t From);
        /** Evicts unretained, idle entries beyond the limits. */
        void Evict();
        Entry& Create(const QString& Key, const QString& Kind, const QString& Id);

        std::map<QString, std::unique_ptr<Entry>> Entries;
        std::uint64_t NextGeneration = 0;
        std::uint64_t UseClock = 0;
        std::int64_t RefreshIntervalMs = 30'000;
        std::size_t MaxEntries = 16;
        std::size_t MaxTracks = 60'000;
        /** The queue that grows with Key's later batches. */
        struct Follow {
            QString Key;
            QueueContext::Kind Type = QueueContext::Kind::None;
            std::string ContextId;
            std::size_t Queued = 0;
        } Following;
        LoaderFn Loader;
        ContinuationFn Continuation;
        LibraryLookupFn LibraryLookup;
        QueueExtendFn QueueExtend;
        /** The library as of the last FollowLibrary (what "changed" is measured against). */
        std::shared_ptr<const LibrarySnapshot> LastLibrary;
        /** LibraryUpdated subscription (AttachToLibraryUpdates). */
        std::vector<EventSubscription> Subscriptions;
    };
} // namespace unsignedhx
