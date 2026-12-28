#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "engine/Public/Auth/AccountIdentity.h"
#include "engine/Public/Auth/CookieJar.h"
#include "engine/Public/Core/RateLimiter.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/InnerTube/ClientProfile.h"
#include "engine/Public/InnerTube/ContextBootstrap.h"

namespace unsignedhx {
    class HttpClient;
    struct HttpRequest;

    /**
     * @brief Authenticated, rate-limited client for YouTube Music's internal API (`/youtubei/v1/*`).
     *
     * Each call:
     * 1. waits on the account-safety RateLimiter (burst 5, 1 req/s, up to 400ms human-like jitter)
     * 2. gets the current InnerTubeConfig (cached, daily refresh)
     * 3. builds `context` + headers (SAPISIDHASH, AuthUser, visitor id, client name/version) for the
 *    active AccountIdentity: `X-Goog-AuthUser` and, for a brand account,
 *    `context.user.onBehalfOfUser` plus `X-Goog-PageId` (1.7.3)
     * 4. POSTs to `https://music.youtube.com/youtubei/v1/<endpoint>?prettyPrint=false`
     * 5. maps HTTP status to ErrorCode and parses the body with size and depth limits.
     *
     * On a 401 it refreshes the context once and retries, which covers a rotated
     * visitorData or clientVersion.
     *
     * @note Thread-safe. Blocks the calling (worker) thread.
     * @warning Never log request or response bodies above Debug, because they contain the user's library.
     * @see docs/engine/INNERTUBE.md
     */
    class InnerTubeClient {
    public:
        /**
         * @param InHttp Shared HTTP client.
         * @param InBootstrap Context source.
         */
        InnerTubeClient(HttpClient& InHttp, ContextBootstrap& InBootstrap);

        /** @brief Replaces the session cookies (after login, import or sign-out). Invalidates the cached context. */
        void SetCookies(CookieJar Jar);

        /** @brief True if signed-in cookies are loaded. */
        bool HasSession() const;

        /**
         * @brief Selects the identity every following request acts as (1.7.3).
         *
         * SAPISIDHASH is unchanged: the SAPISID cookies belong to the browser session, which all
         * its accounts share. The cached context is re-fetched for the new AuthUser on next use.
         * @note Requests already in flight finish as the previous identity.
         */
        void SetIdentity(const AccountIdentity& Identity);

        /** @brief The identity requests act as now. */
        AccountIdentity GetIdentity() const;

        /**
         * @brief Called (on the requesting thread) when a request made as a non-default identity
         *        fails with 401 (after the refresh retry) or a non-bot 403: the identity may be
         *        stale. The engine then re-checks the accounts list; it must not block.
         */
        void SetIdentityRejectedCallback(std::function<void(const AccountIdentity&, ErrorCode)> Callback);

        /**
         * @brief Calls an InnerTube endpoint.
         *
         * Only read endpoints (IsReadOnlyEndpoint) are retried after a timeout, a dropped
         * connection, 429 or 5xx. A call that changes data (like, subscribe, playlist create or
         * edit, feedback) is retried only when it never left (DNS or connect failure), so it
         * can't happen twice (ADR-0236). A 401 is answered by a context refresh and one resend
         * for every endpoint: the server refused it, so nothing changed.
         * @param Endpoint e.g. "browse", "next", "search", "account/account_menu".
         * @param Body Request-specific fields; `context` is added automatically.
         * @param Token Cancellation.
         * @return Parsed response JSON, or a mapped error (AuthExpired, Forbidden, BotCheck, NotFound, RateLimited, HttpError).
         */
        Result<nlohmann::json> Post(std::string_view Endpoint, nlohmann::json Body, const std::stop_token& Token = {});

        /**
         * @brief Calls an endpoint as a different InnerTube client (stream strategy chain, 3.1.1).
         *
         * Rate-limited like Post. hl/gl/visitorData come from the current config; client
         * identity, User-Agent and host come from Profile. Cookies are only sent if the
         * profile supports them.
         */
        Result<nlohmann::json> PostAs(const ClientProfile& Profile, std::string_view Endpoint, nlohmann::json Body, const std::stop_token& Token = {});

        /**
         * @brief Fetches the web client's account switcher, `GET /getAccountSwitcherEndpoint`
         *        (what music.youtube.com itself calls when "Switch account" opens; recon 2026-11-27).
         *
         * Rate-limited like Post and signed like it (cookies, SAPISIDHASH, AuthUser). The fixed
         * path is the only one this can fetch. The `)]}'` anti-JSON-hijacking prefix is removed.
         * @return NotSignedIn without a session; the parsed JSON (`{"code":"SUCCESS","data":{...}}`).
         */
        Result<nlohmann::json> GetAccountSwitcher(const std::stop_token& Token = {});

        /**
         * @brief Sends one playback-stats ping (PlaybackReporter, 4.9) with the account session.
         *
         * The URL comes from a `/player` response (untrusted) and the request carries the
         * session cookies, so it is checked with IsAllowedStatsUrl first. Rate-limited like Post.
         * @return NotSignedIn without a session (nothing is sent); InvalidArgument for a
         *         disallowed URL; HttpError for a non-2xx answer.
         */
        Result<void> SendStatsPing(const std::string& Url, const std::stop_token& Token = {});

        /**
         * @brief True for `https://{s,music,www}.youtube.com/api/stats/...` only: no userinfo,
         *        port or other host. Public for tests.
         */
        static bool IsAllowedStatsUrl(std::string_view Url);

        /**
         * @brief True for the endpoints that only read (browse, next, search, player, queue,
         *        search suggestions, account menu and list): safe to send twice. Everything
         *        else, including endpoints added later, counts as changing data (ADR-0236).
         * @note Public and pure for tests.
         */
        static bool IsReadOnlyEndpoint(std::string_view Endpoint);

        /** @brief Current config (fetching if needed). Exposed for AccountManager and the stream resolver. */
        Result<InnerTubeConfig> GetConfig(bool bForceRefresh = false);

        /**
         * @brief Builds the `context` object sent with every call.
         * @note Public and pure for tests.
         */
        static nlohmann::json BuildContext(const InnerTubeConfig& Config, std::string_view UserAgent, const AccountIdentity& Identity = {});

        /**
         * @brief Adds the signed-in session headers for Identity: Cookie, Authorization
         *        (SAPISIDHASH over Origin), `X-Goog-AuthUser` and, for a brand account, `X-Goog-PageId`.
         * @note Public and pure for tests. Callers check Jar.HasSignedInSession() first.
         */
        static void ApplySessionHeaders(HttpRequest& Request, const CookieJar& Jar, std::string_view Origin, const AccountIdentity& Identity, std::int64_t UnixSeconds);

        /**
         * @brief Maps an HTTP status (plus body hints) to an ErrorCode, or None for success.
         * @note Public and pure for tests.
         */
        static ErrorCode MapStatus(long Status, std::string_view Body);

        /**
         * @brief Requests sent so far through the rate limiter (Post, PostAs, stats pings, 401 retries).
         * @note Lets live tests report and bound their traffic against the account.
         */
        std::uint64_t GetRequestCount() const;

    private:
        /** Waits for a RateLimiter slot and counts the request; false if cancelled. */
        bool AcquireSlot(const std::stop_token& Token);
        /** One attempt, no 401 retry. */
        Result<nlohmann::json> PostOnce(std::string_view Endpoint, const nlohmann::json& Body, const InnerTubeConfig& Config, const AccountIdentity& Identity,
                                        const std::stop_token& Token);

        /** Shared HTTP client. */
        HttpClient& Http;
        /** Context source. */
        ContextBootstrap& Bootstrap;
        /** Guards Cookies, Identity and OnIdentityRejected. */
        mutable std::mutex CookieMutex;
        /** Session cookies (secrets; never exposed). */
        CookieJar Cookies;
        /** Which account of the session requests act as (not a secret). */
        AccountIdentity Identity;
        /** Stale-identity hook (SetIdentityRejectedCallback). */
        std::function<void(const AccountIdentity&, ErrorCode)> OnIdentityRejected;
        /** Account-safety throttle for every InnerTube call (CONTRIBUTING.md rule 6). */
        RateLimiter Limiter{5, 1.0, std::chrono::milliseconds{400}};
        /** Requests that got a limiter slot (GetRequestCount). */
        std::atomic<std::uint64_t> RequestCount{0};
    };
} // namespace unsignedhx
