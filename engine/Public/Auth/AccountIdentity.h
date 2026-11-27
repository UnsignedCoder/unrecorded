#pragma once
#include <string>
#include <string_view>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    /**
     * @brief Which identity InnerTube requests act as: a Google account of the browser session
     *        and, optionally, one of its brand accounts (channels).
     *
     * Google indexes every account signed in to one browser session as `X-Goog-AuthUser`
     * (0, 1, 2 …). A brand account under one of them is selected with the page id, sent as
     * `context.user.onBehalfOfUser` (and the `X-Goog-PageId` header, as the web client does).
     * Neither value is a secret: they are persisted in `settings.json` (`account.auth_user`,
     * `account.page_id`) and shown in logs as the short StorageKey only.
     *
     * Both values come from untrusted responses or a hand-editable file, so they are only built
     * through Make(), which validates them.
     *
     * @see docs/engine/AUTH.md (Accounts and brand accounts), ADR-0130
     */
    struct AccountIdentity {
        /** Highest `X-Goog-AuthUser` accepted. Google allows 10 accounts per session (0..9). */
        static constexpr int MaxAuthUser = 9;

        /** `X-Goog-AuthUser` index of the Google account. */
        int AuthUser = 0;
        /** Brand account page id (decimal digits), empty for the Google account itself. */
        std::string PageId;

        /**
         * @brief Validated constructor.
         * @param InAuthUser 0..MaxAuthUser.
         * @param InPageId Empty, or 10 to 32 ASCII digits.
         * @return InvalidArgument for anything else.
         */
        static Result<AccountIdentity> Make(int InAuthUser, std::string InPageId = {});

        /** @brief True for a page id we accept: 10 to 32 ASCII digits (real ones have 21). */
        static bool IsValidPageId(std::string_view Candidate);

        /** @brief The first Google account, no brand account: what a fresh install uses. */
        bool IsDefault() const { return AuthUser == 0 && PageId.empty(); }

        /** @brief True when a brand account is selected. */
        bool IsBrand() const { return !PageId.empty(); }

        /**
         * @brief Suffix for per-identity files: empty for the default identity (so existing
         *        `metadata.json`, `queue.json` and `listening.db` keep working), otherwise
         *        "-" plus 16 hex digits of SHA-256 over the identity.
         *
         * The page id itself never appears in a file name, which keeps it out of diagnostic
         * bundle listings.
         */
        std::string StorageSuffix() const;

        /** @brief Same identity. */
        bool operator==(const AccountIdentity& Other) const = default;
    };
} // namespace unsignedhx
