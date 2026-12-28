#pragma once
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json_fwd.hpp>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    class HttpClient;
    class CookieJar;

    /**
     * @brief The values YTM's own web client is configured with, read from `ytcfg.set({...})`.
     *
     * Everything here changes over time (clientVersion roughly daily, the player id
     * weekly), so nothing is hardcoded. See docs/engine/INNERTUBE.md (recon results).
     */
    struct InnerTubeConfig {
        /** "WEB_REMIX" for the YouTube Music web client. */
        std::string ClientName = "WEB_REMIX";
        /** e.g. "1.20261124.13.00". */
        std::string ClientVersion;
        /** Numeric client id sent as X-Youtube-Client-Name (67 = WEB_REMIX). */
        int ClientNameId = 67;
        /** Present in ytcfg; not required for authenticated calls. */
        std::string ApiKey;
        /** Visitor id, sent as context.client.visitorData and X-Goog-Visitor-Id. */
        std::string VisitorData;
        /** UI language / region, e.g. "en-GB" / "NG". */
        std::string Hl = "en";
        std::string Gl = "US";
        /** Relative base.js path, e.g. "/s/player/b485e332/player_es6.vflset/en_GB/base.js". */
        std::string PlayerJsUrl;
        /** Player id parsed from PlayerJsUrl ("b485e332"). */
        std::string PlayerId;
        /** ytcfg LOGGED_IN. */
        bool bLoggedIn = false;
        /** ytcfg IS_SUBSCRIBER: YouTube Music Premium (ADR-0008 gates the native engine on it). */
        bool bIsSubscriber = false;
        /** ytcfg SESSION_INDEX, sent as X-Goog-AuthUser. */
        std::string SessionIndex = "0";
        /** ytcfg DATASYNC_ID (account-bound; used for PoToken binding in Phase 3). */
        std::string DataSyncId;
        /** When this config was fetched (Unix seconds). */
        std::int64_t FetchedAtUnix = 0;
        /** The `?authuser=` the page was fetched for (1.7.3): IS_SUBSCRIBER and DATASYNC_ID belong to that account. */
        int FetchedForAuthUser = 0;

        /** @brief Serialised form for the on-disk cache. */
        nlohmann::json ToJson() const;
        /** @brief Inverse of ToJson; missing fields keep their defaults. */
        static InnerTubeConfig FromJson(const nlohmann::json& Json);
    };

    /**
     * @brief Fetches and caches InnerTubeConfig from the music.youtube.com page.
     *
     * One GET of the home page (signed in when cookies are available) per TTL, normally
     * 24h, cached on disk so cold starts don't hit the network. Extraction is pure and
     * unit-tested (ExtractYtcfg).
     *
     * @note Thread-safe.
     * @see InnerTubeClient
     */
    class ContextBootstrap {
    public:
        /**
         * @param InHttp Shared HTTP client.
         * @param InCacheFile Where to persist the config (e.g. cache/innertube_context.json).
         * @param InTtl How long a fetched config stays fresh.
         */
        ContextBootstrap(HttpClient& InHttp, std::filesystem::path InCacheFile, std::chrono::seconds InTtl = std::chrono::hours(24));

        /**
         * @brief Returns a fresh-enough config, fetching if the cache is stale or bForceRefresh is set.
         * @param Cookies Session cookies; null fetches the signed-out page.
         * @param bForceRefresh Ignore the cache (used after a 401 or a version mismatch).
         * @param AuthUser Google account index of the session (1.7.3). A cached config fetched for
         *        another index is stale; a signed-in fetch for a non-zero index asks for
         *        `https://music.youtube.com/?authuser=N`.
         */
        Result<InnerTubeConfig> Get(const CookieJar* Cookies, bool bForceRefresh = false, int AuthUser = 0);

        /** @brief Drops the cached config (sign out / account switch). */
        void Invalidate();

        /**
         * @brief Pure extraction: merges every `ytcfg.set({...})` object in a page into a config.
         *
         * Looks at the first 64 `ytcfg.set({` calls, each object at most 8 MiB, so a hostile
         * page costs linear time (ADR-0238).
         * @return ParseError if no ytcfg block with a client version is found.
         */
        static Result<InnerTubeConfig> ExtractYtcfg(std::string_view Html);

        /**
         * @brief True if a cached config fetched at FetchedAtUnix is younger than MaxAge at Now.
         *        A fetch time more than five minutes in the future (a clock that was ahead, a
         *        damaged cache file) is stale: `Now - FetchedAt < Ttl` alone kept such a config
         *        forever (ADR-0236).
         * @note Public and pure for tests.
         */
        static bool IsWithinTtl(std::int64_t FetchedAtUnix, std::int64_t Now, std::chrono::seconds MaxAge);

    private:
        /** Shared HTTP client. */
        HttpClient& Http;
        /** On-disk cache location. */
        std::filesystem::path CacheFile;
        /** Freshness window. */
        std::chrono::seconds Ttl;
        /** Guards Cached. */
        std::mutex Mutex;
        /** In-memory copy of the last good config. */
        std::optional<InnerTubeConfig> Cached;
    };
} // namespace unsignedhx
