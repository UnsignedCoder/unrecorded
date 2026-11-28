#pragma once
#include <filesystem>
#include <string_view>
#include <vector>

namespace unsignedhx {
    /**
     * @brief Every file on this PC that belongs to one identity, named by its storage suffix
     *        (ADR-0173: empty for the legacy owner, "-<account key>" otherwise).
     *
     * The one list both the identity binding (Engine startup and ApplyIdentity) and
     * Engine::RemoveAccount read, so a new per-identity file can't be bound without also being
     * deleted when the account is removed (own-code review 2026-11-28: the v19 detail page cache
     * was bound but left behind by RemoveAccount, ADR-0224).
     */
    struct AccountFiles {
        /** The library snapshot, `<data>/metadata<suffix>.json`. */
        std::filesystem::path Metadata;
        /** The queue and last-song resume point, `<data>/queue<suffix>.json`. */
        std::filesystem::path Queue;
        /** The listening history database, `<data>/listening<suffix>.db`. */
        std::filesystem::path Listening;
        /** The shelf page cache, `<cache>/pages<suffix>.json` (v14). */
        std::filesystem::path Pages;
        /** The album and artist cache, `<cache>/details<suffix>.json` (v19). */
        std::filesystem::path Details;

        /**
         * @brief The files of the identity with storage suffix Suffix.
         * @param Suffix   "" or "-<16 hex>" (AccountDirectory::StorageSuffix / SuffixOfKey).
         * @param DataDir  Paths::GetDataDir().
         * @param CacheDir Paths::GetCacheDir().
         */
        static AccountFiles For(std::string_view Suffix, const std::filesystem::path& DataDir, const std::filesystem::path& CacheDir);

        /**
         * @brief Every path to delete when the identity is removed: the five files above, the
         *        database's `-wal`/`-shm`, the quarantined `queue….json.corrupt`, and the
         *        database's quarantined or backup copies (`listening<suffix>.db.*.bak`,
         *        `….corrupt`, `….corrupt-wal`, `….corrupt-shm`) found in the data folder.
         *        Paths that don't exist are included for the fixed names, so callers just try.
         */
        std::vector<std::filesystem::path> AllForRemoval() const;

        /**
         * @brief Deletes AllForRemoval(). A link (symbolic link or other reparse point) is never
         *        followed or removed: it is skipped. @return The number of files deleted.
         */
        int DeleteAll() const;
    };
} // namespace unsignedhx
