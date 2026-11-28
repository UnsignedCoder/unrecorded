#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "engine/Public/Auth/AccountIdentity.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/InnerTube/AccountManager.h"

namespace unsignedhx {
    /**
     * @brief One row of the account directory: which stable account key sat at which identity
     *        in the last successful accounts list.
     */
    struct AccountDirectoryEntry {
        /** Where the account was (AuthUser index + page id). */
        AccountIdentity Identity;
        /** Its stable key (AccountDirectory::MakeAccountKey): 16 lower-case hex digits. */
        std::string Key;

        /** @brief Same row. */
        bool operator==(const AccountDirectoryEntry& Other) const = default;
    };

    /**
     * @brief What ChooseStartIdentity decided, and why (for the toast and the log).
     */
    struct StartIdentityChoice {
        /** Why the target was picked. */
        enum class Rule {
            /** The user's default account is in the session. */
            Default,
            /** The remembered identity, still at the same index. */
            Remembered,
            /** The remembered account, now at another AuthUser index (Google renumbered). */
            Reanchored,
            /** The remembered account is gone: the stale-identity fallback. */
            Fallback,
        };

        /** The identity to act as. */
        AccountIdentity Target;
        /** Why. */
        Rule Why = Rule::Remembered;
        /** The engine fell back on its own (the remembered identity is gone): a degraded switch. */
        bool bDegraded = false;
        /** A default key is set but that account isn't in this session (non-fatal notice). */
        bool bDefaultMissing = false;
    };

    /**
     * @brief The engine-owned `accounts.json`: which stable account key sat at which identity
     *        when the accounts list was last fetched, and who owns the legacy unsuffixed files.
     *
     * Google renumbers `X-Goog-AuthUser` indices when an account is added to the session, so an
     * index alone does not say who a person is. The key (a hash over the account's Google user
     * id and page id) does. Per-identity files are named by key once it is known, which keeps
     * one person's library, queue and history from loading for another after a reorder.
     *
     * The file is hand-editable: everything is validated on load, and a broken file is the
     * same as an empty one (offline start falls back to index-based names, as before).
     * Raw Google ids are never stored here, only the hash.
     *
     * Not thread-safe: the engine guards its instance with a mutex.
     *
     * @see docs/engine/AUTH.md (Default account and stable account keys), ADR-0173, ADR-0174
     */
    class AccountDirectory {
    public:
        /** Highest number of rows kept (Google allows 10 accounts per session, plus their brand accounts). */
        static constexpr std::size_t MaxEntries = 64;

        /**
         * @brief The stable key of an account: 16 lower-case hex digits, the first 8 bytes of
         *        SHA-256 over `"gaia=<userId>|pageid=<pageId>"`.
         * @param UserId The Google user id (1 to 64 ASCII digits).
         * @param PageId Empty, or a valid page id (AccountIdentity::IsValidPageId).
         * @return Empty for an invalid user id or page id.
         */
        static std::string MakeAccountKey(std::string_view UserId, std::string_view PageId);

        /** @brief True for 1 to 64 ASCII digits (the accepted shape of a Google user id). */
        static bool IsValidUserId(std::string_view Candidate);

        /** @brief True for exactly 16 lower-case hex digits. */
        static bool IsValidKey(std::string_view Candidate);

        /**
         * @brief Reads a directory from JSON, dropping every invalid row (logged as a count).
         * @return InvalidArgument if the document is not an object.
         */
        static Result<AccountDirectory> FromJson(const nlohmann::json& Document);

        /** @brief The JSON form `{"version":1,"legacy_owner":"…","known":[{"auth_user","page_id","key"}],"removed":["…"]}`. */
        nlohmann::json ToJson() const;

        /**
         * @brief Loads `accounts.json`. A missing file gives an empty directory; an unreadable or
         *        malformed one is logged and also gives an empty directory (never fatal).
         */
        static AccountDirectory Load(const std::filesystem::path& File);

        /** @brief Writes it atomically (WriteFileAtomic). */
        Result<void> Save(const std::filesystem::path& File) const;

        /**
         * @brief Takes a fresh accounts list: replaces the known rows with the listed ones that
         *        have a key, and sets the legacy owner if it is unset (the key of AuthUser 0
         *        without a page id: who wrote the unsuffixed files on every earlier version).
         * @return True if anything changed (the caller saves).
         */
        bool Update(const std::vector<AccountListEntry>& List);

        /**
         * @brief Drops the known rows but keeps the legacy owner (a new or no session: its
         *        AuthUser indices may mean other people; the owner describes files on disk).
         */
        void ForgetKnown() { Known.clear(); }

        /** @brief The key last seen at Identity, or empty if unknown. */
        std::string KeyOf(const AccountIdentity& Identity) const;

        /** @brief Where Key was last seen, or nullopt. */
        std::optional<AccountIdentity> IdentityOf(std::string_view Key) const;

        /**
         * @brief Suffix for Identity's per-identity files: when its key is known, empty for the
         *        legacy owner and "-<key>" for anyone else; otherwise the index-based
         *        AccountIdentity::StorageSuffix() (unchanged behaviour while offline with no mapping).
         */
        std::string StorageSuffix(const AccountIdentity& Identity) const;

        /** @brief Key owning the legacy unsuffixed files, or empty when not decided yet. */
        const std::string& GetLegacyOwner() const { return LegacyOwner; }

        /** @brief The known rows. */
        const std::vector<AccountDirectoryEntry>& GetKnown() const { return Known; }
        /**
         * @brief v16: the account was removed from Unrecorded by the user (it stays in Google's
         *        session, but the app never lists it as switchable, opens it, or keeps its files).
         */
        bool IsRemoved(std::string_view Key) const;
        /** @brief v16: marks Key removed. @return True if it changed (a valid key not yet removed). */
        bool MarkRemoved(std::string_view Key);
        /** @brief v16: takes Key off the removed list ("Add back"). @return True if it was there. */
        bool Restore(std::string_view Key);
        /** @brief v16: forgets every removal (a full sign-out: the next session starts clean). */
        void ClearRemoved() { Removed.clear(); }
        /** @brief v16: the removed keys. */
        const std::vector<std::string>& GetRemoved() const { return Removed; }
        /**
         * @brief v16: the storage suffix of a key's files: empty for the legacy owner, "-<key>"
         *        otherwise; empty for an invalid key or while the legacy owner is undecided
         *        (callers must not treat that empty result as "delete the unsuffixed files"
         *        unless Key is the legacy owner).
         */
        std::string SuffixOfKey(std::string_view Key) const;

        /**
         * @brief The startup rule (pure, for tests). In order:
         *        1. DefaultKey set and listed (enabled): that identity.
         *        2. The remembered identity's account (its key in Cached) listed: follow the
         *           person to wherever it is now (Reanchored if the index moved).
         *        3. A remembered brand account gone but its owner's account listed: the owner.
         *        4. Key unknown: the index-based stale rule (AccountManager::ChooseFallback).
         *        5. Key known and gone: the default identity (degraded).
         * @param DefaultKey The user's default account key, or empty.
         * @param Remembered The identity the user last used (settings.json).
         * @param Cached The directory as it was before this list arrived (who was where last time).
         * @param List The fresh accounts list (with keys).
         */
        static StartIdentityChoice ChooseStartIdentity(std::string_view DefaultKey, const AccountIdentity& Remembered, const AccountDirectory& Cached,
                                                       const std::vector<AccountListEntry>& List);

    private:
        /** Key that owns the legacy unsuffixed files (empty = undecided). */
        std::string LegacyOwner;
        /** Rows from the last list. */
        std::vector<AccountDirectoryEntry> Known;
        /** v16: keys the user removed from Unrecorded. */
        std::vector<std::string> Removed;
    };
} // namespace unsignedhx
