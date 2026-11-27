#pragma once
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Model/Models.h"

namespace unsignedhx {
    /** @brief A shelf page as it was last fetched, and when (API v14). */
    struct CachedShelfPage {
        /** The first page of shelves (no continuation pages). */
        ShelfPage Page;
        /** When it was fetched (ms since the Unix epoch). */
        std::int64_t SavedAtMs = 0;
    };

    /**
     * @brief The last first page of every shelf page (Home, Explore, moods, charts, "See all"),
     *        in memory and on disk, per account identity (ADR-0181).
     *
     * Pages render from here at once and are refreshed in the background (stale-while-revalidate,
     * docs/ui/QT_UI.md). One JSON file per identity, `cache/pages<suffix>.json` (the same suffix as
     * `metadata<suffix>.json`), so accounts never see each other's pages. Rebind() switches files
     * and drops the memory copy; nothing of the previous identity survives a switch.
     *
     * **Bounded.** At most MaxEntries pages and MaxFileBytes on disk; the least recently fetched
     * pages go first. A page bigger than MaxPageBytes is not kept.
     *
     * **Untrusted on load.** The file is versioned and validated: oversize, malformed, wrong
     * version or out-of-bounds content is dropped as a whole (a cache miss, never a crash), and
     * every field is read type-checked. Pages hold no secrets: what InnerTube showed (titles,
     * thumbnails, ids, continuation tokens). Cookies and SAPISID never reach this class.
     *
     * **Writes** are atomic (WriteFileAtomic) and serialised by WriteMutex; Put is called on
     * engine workers, never on the GUI thread.
     *
     * @note Thread-safe: Mutex guards Path, Entries, Epoch and bLoadPending; WriteMutex serialises file writes.
     * @see docs/engine/CACHE_AND_ENCRYPTION.md, docs/SECURITY.md (page cache)
     */
    class PageCache {
    public:
        /** File format version; anything else is ignored. */
        static constexpr int FormatVersion = 1;
        /** Pages kept per identity. */
        static constexpr std::size_t MaxEntries = 24;
        /** Largest file written (and read). */
        static constexpr std::size_t MaxFileBytes = 3 * 1024 * 1024;
        /** Largest single page kept. */
        static constexpr std::size_t MaxPageBytes = 768 * 1024;
        /** Longest key accepted. */
        static constexpr std::size_t MaxKeyBytes = 512;

        PageCache() = default;

        /** @brief The cache key of a browse page ("FEmusic_home", "FEmusic_home|<params>"). */
        static std::string KeyOf(const std::string& BrowseId, const std::string& Params);

        /**
         * @brief Points the cache at File and loads it (blocking I/O; call off the GUI thread or
         *        at startup). A missing, corrupt or foreign file leaves the cache empty.
         * @param File The identity's page file (empty = memory only, nothing persisted).
         * @return How many pages were loaded.
         */
        std::size_t Rebind(std::filesystem::path File);

        /**
         * @brief Rebind in two halves, for startup: points the cache at File now (readers wait
         *        for the load) and returns the epoch to hand to FinishLoad on a worker.
         * @param File The identity's page file (empty = memory only).
         * @return The new binding's epoch.
         */
        std::uint64_t BeginRebind(std::filesystem::path File);
        /**
         * @brief Reads the file bound by BeginRebind (blocking I/O: a worker) and releases waiting readers.
         * @param ForEpoch BeginRebind's result; a newer binding makes this a no-op.
         * @return How many pages were loaded.
         */
        std::size_t FinishLoad(std::uint64_t ForEpoch);

        /**
         * @brief The cached page for Key, or nullopt. Never touches the disk; while a startup load
         *        (BeginRebind) is still running it waits for it, at most 2 s.
         */
        std::optional<CachedShelfPage> Get(const std::string& Key) const;

        /** @brief The binding generation; Put with an older one is dropped (an account switch happened). */
        std::uint64_t GetEpoch() const;

        /**
         * @brief Stores Page under Key and writes the file (blocking I/O: engine workers only).
         * @param Key KeyOf(browseId, params).
         * @param Page A first page as parsed (continuation pages are never stored).
         * @param NowMs Fetch time.
         * @param ExpectedEpoch The epoch when the request started: a newer binding drops the page.
         * @return True if stored.
         */
        bool Put(const std::string& Key, const ShelfPage& Page, std::int64_t NowMs, std::uint64_t ExpectedEpoch);

        /** @brief Forgets every page and deletes the bound file (sign-out). */
        void Clear();

        /** @brief Number of pages held. */
        std::size_t Size() const;

        /**
         * @brief Parses a page file's text (public for tests and fuzzing).
         * @return The entries, or an error for anything not exactly the expected shape.
         */
        static Result<std::map<std::string, CachedShelfPage>> Parse(std::string_view Text);

    private:
        /** Writes Snapshot to File (WriteMutex held). */
        static Result<void> Write(const std::filesystem::path& File, const std::map<std::string, CachedShelfPage>& Snapshot);

        mutable std::mutex Mutex;
        /** Signalled when a pending load finishes (or is superseded). */
        mutable std::condition_variable LoadDone;
        std::mutex WriteMutex;
        std::filesystem::path Path;
        std::map<std::string, CachedShelfPage> Entries;
        std::uint64_t Epoch = 0;
        /** BeginRebind ran and its FinishLoad hasn't yet. Guarded by Mutex. */
        bool bLoadPending = false;
    };
} // namespace unsignedhx
