#pragma once
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "engine/Public/Auth/AccountIdentity.h"
#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    class InnerTubeClient;

    /**
     * @brief The signed-in user as the UI shows them. No secrets in here.
     */
    struct AccountInfo {
        /** Display name. */
        std::string Name;
        /** "@handle", may be empty. */
        std::string Handle;
        /** Avatar URL (largest available). */
        std::string PhotoUrl;
        /** YouTube Music Premium. Gates the native engine (ADR-0008). */
        bool bIsPremium = false;
        /** The page reported a signed-in session. */
        bool bLoggedIn = false;
    };

    /**
     * @brief One row of the account switcher: a Google account of the session or a brand
     *        account under one. No secrets, no email addresses.
     */
    struct AccountListEntry {
        /** What to switch to (validated AuthUser index and page id). */
        AccountIdentity Identity;
        /** Display name (control characters stripped, at most 200 bytes). */
        std::string Name;
        /** "@handle", may be empty. */
        std::string Handle;
        /** Secondary line YouTube shows ("2 subscribers", "No channel"), may be empty. */
        std::string Byline;
        /** Avatar URL (https only), may be empty. */
        std::string PhotoUrl;
        /** The identity the response was made for (the one currently active). */
        bool bSelected = false;
        /** The identity has a YouTube channel. */
        bool bHasChannel = false;
        /** YouTube shows it greyed out (cannot be selected). */
        bool bDisabled = false;
        /**
         * v13: stable account key (AccountDirectory::MakeAccountKey): 16 lower-case hex digits
         * of SHA-256 over the account's Google user id and page id. Unlike the AuthUser index it
         * survives Google renumbering the session's accounts. Empty when the response carried
         * no valid user id. The raw ids are never kept; only this hash is.
         */
        std::string AccountKey;
        /**
         * v16: the user removed this account from Unrecorded (Engine::RemoveAccount). It is still
         * in Google's session, so the list carries it (for "Add back"), but the engine never
         * switches to it or opens it at start.
         */
        bool bRemoved = false;
    };

    /**
     * @brief Reads account identity and Premium status.
     *
     * Premium comes from ytcfg `IS_SUBSCRIBER` (recon 2026-11-25), and identity from the
     * `account/account_menu` endpoint.
     *
     * @see docs/engine/AUTH.md
     */
    class AccountManager {
    public:
        explicit AccountManager(InnerTubeClient& InClient);

        /** @brief Fetches the account. NotSignedIn if there's no session. */
        Result<AccountInfo> FetchAccount(const std::stop_token& Token = {});

        /**
         * @brief Pure parser for an `account/account_menu` response.
         * @note Public for fixture tests. Missing fields are logged as parser drift.
         */
        static Result<AccountInfo> ParseAccountMenu(const nlohmann::json& Response);

        /**
         * @brief Lists the identities of the session: `GET /getAccountSwitcherEndpoint` (what the
         *        web client uses), falling back to InnerTube `account/accounts_list` if that fails
         *        or changes shape. One rate-limited request normally, two at most.
         * @return NotSignedIn without a session.
         */
        Result<std::vector<AccountListEntry>> FetchAccountsList(const std::stop_token& Token = {});

        /**
         * @brief Pure parser for an accounts list: the InnerTube `account/accounts_list` answer or
         *        the web page's `getAccountSwitcherEndpoint` (`{"data": {...}}`, `)]}'` prefix removed).
         *
         * Every `accountItem` is read: the AuthUser index from its sign-in URL (`authuser=`), the
         * page id from a `pageIdToken`, the sign-in URL's `pageid=`, or a delegated
         * `datasyncIdToken` (`<pageId>||<userId>`). Items whose ids fail validation are dropped
         * and logged as parser drift (never with their values). Duplicates are merged.
         * The AccountKey comes from the Google user id in the `datasyncIdToken` (`<userId>||` or
         * `<pageId>||<userId>`), else `accountStateToken.obfuscatedGaiaId`; an item without a
         * valid one keeps an empty key (counted as drift).
         * @return ParseError if the shape is not recognised at all; an empty list is never returned.
         */
        static Result<std::vector<AccountListEntry>> ParseAccountsList(const nlohmann::json& Response);

        /**
         * @brief The stale-identity rule (1.7.3, security): nullopt while Active is listed and
         *        enabled; otherwise what to fall back to: a brand account's own Google account if
         *        that is listed, else the default identity. Pure, for tests.
         */
        static std::optional<AccountIdentity> ChooseFallback(const AccountIdentity& Active, const std::vector<AccountListEntry>& List);

    private:
        /** Shared InnerTube client. */
        InnerTubeClient& Client;
    };
} // namespace unsignedhx
