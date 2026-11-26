#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "engine/Public/Auth/CookieJar.h"
#include "engine/Public/Core/RateLimiter.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/InnerTube/ClientProfile.h"
#include "engine/Public/InnerTube/ContextBootstrap.h"

namespace unsignedhx {
    class HttpClient;

    /**
     * @brief Authenticated, rate-limited client for YouTube Music's internal API (`/youtubei/v1/*`).
     *
     * Each call:
     * 1. waits on the account-safety RateLimiter (burst 5, 1 req/s, up to 400ms human-like jitter)
     * 2. gets the current InnerTubeConfig (cached, daily refresh)
     * 3. builds `context` + headers (SAPISIDHASH, AuthUser, visitor id, client name/version)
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
         * @brief Calls an InnerTube endpoint.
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

        /** @brief Current config (fetching if needed). Exposed for AccountManager and the stream resolver. */
        Result<InnerTubeConfig> GetConfig(bool bForceRefresh = false);

        /**
         * @brief Builds the `context` object sent with every call.
         * @note Public and pure for tests.
         */
        static nlohmann::json BuildContext(const InnerTubeConfig& Config, std::string_view UserAgent);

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
        Result<nlohmann::json> PostOnce(std::string_view Endpoint, const nlohmann::json& Body, const InnerTubeConfig& Config, const std::stop_token& Token);

        /** Shared HTTP client. */
        HttpClient& Http;
        /** Context source. */
        ContextBootstrap& Bootstrap;
        /** Guards Cookies. */
        mutable std::mutex CookieMutex;
        /** Session cookies (secrets; never exposed). */
        CookieJar Cookies;
        /** Account-safety throttle for every InnerTube call (CONTRIBUTING.md rule 6). */
        RateLimiter Limiter{5, 1.0, std::chrono::milliseconds{400}};
        /** Requests that got a limiter slot (GetRequestCount). */
        std::atomic<std::uint64_t> RequestCount{0};
    };
} // namespace unsignedhx
