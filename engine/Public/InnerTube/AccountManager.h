#pragma once
#include <stop_token>
#include <string>

#include <nlohmann/json_fwd.hpp>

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

    private:
        /** Shared InnerTube client. */
        InnerTubeClient& Client;
    };
} // namespace unsignedhx
