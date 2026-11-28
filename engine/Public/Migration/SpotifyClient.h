#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <stop_token>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "engine/Public/Core/RateLimiter.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Migration/MigrationTypes.h"
#include "engine/Public/Net/HttpClient.h"

namespace unsignedhx {
    /** @brief Where the Spotify client sends requests (tests point both at a loopback fake). */
    struct SpotifyEndpoints {
        /** Accounts service (authorize + token). */
        std::string AccountsBase = "https://accounts.spotify.com";
        /** Web API base, without a trailing slash. */
        std::string ApiBase = "https://api.spotify.com/v1";
        /** Tests only: allow `http://127.0.0.1:<port>` bases (HttpRequest::bAllowLoopbackHttp). */
        bool bAllowLoopbackHttp = false;
        /** Longest Retry-After the client waits out by itself; longer answers become RateLimited. */
        std::chrono::seconds MaxRetryAfter{120};
    };

    /** @brief The signed-in Spotify user, as the UI may show it. */
    struct SpotifyProfile {
        /** Spotify user id (needed to tell owned playlists apart). Not shown. */
        std::string UserId;
        /** Display name (untrusted text). */
        std::string DisplayName;
    };

    /** @brief The first page of Liked Songs: enough to tell "unchanged" without reading everything. */
    struct SpotifyLikedHead {
        /** Total saved tracks. */
        int Total = 0;
        /** Ids of the newest (at most 50), newest first. */
        std::vector<std::string> NewestIds;
    };

    /**
     * @brief A small Spotify Web API client for the migration and the two-way sync (ADR-0191,
     *        ADR-0192): Authorization Code with PKCE, the endpoints a development-mode app still
     *        has after the February 2026 changes, pagination, and 429 handling.
     *
     * Endpoints (development mode, 2026):
     * | Use | Request |
     * |---|---|
     * | Profile | `GET /me` |
     * | Liked Songs | `GET /me/tracks` (50 per page); save/remove `PUT`/`DELETE /me/library?uris=` (40 per call) |
     * | Playlists | `GET /me/playlists`; items `GET /playlists/{id}/items` (owned or collaborative only); `POST`/`DELETE /playlists/{id}/items` (100 per call) |
     * | Albums, artists | `GET /me/albums`, `GET /me/following?type=artist` |
     * | Search | `GET /search?type=track&limit=10` (10 is the development-mode maximum) |
     *
     * Tokens: the access token lives in memory only; the refresh token is handed to
     * OnRefreshToken (the service seals it with SecretProtector, the cookies.bin protection) and
     * is never logged, never returned through the Engine API and never handed to the UI. A 401
     * refreshes once. A 429 waits out Retry-After (capped at MaxRetryAfter, honouring the stop
     * token) and retries up to 3 times; `"reason": "QUOTA_EXCEEDED"` or a longer Retry-After
     * comes back as RateLimited. Every call first takes a slot from the client's own RateLimiter
     * (burst 4, 2 per second), far under Spotify's rolling 30-second window.
     *
     * Pagination follows `next` only when it starts with ApiBase (an untrusted URL is never
     * followed off the API host) and stops at hard caps (20,000 liked songs, 2,000 playlists,
     * 20,000 items per playlist, 5,000 albums or artists).
     *
     * @note Thread-safe. Blocking: call from a worker.
     */
    class SpotifyClient {
    public:
        /** @brief The HTTP transport (HttpClient::Send in production). */
        using SendFn = std::function<Result<HttpResponse>(const HttpRequest&, const std::stop_token&)>;

        /** Scopes the migration and sync ask for: read the library, write liked songs and playlists. */
        static constexpr const char* Scopes =
            "user-library-read user-library-modify playlist-read-private playlist-read-collaborative playlist-modify-private playlist-modify-public user-follow-read";

        /**
         * @param InSend Transport.
         * @param InEndpoints Hosts (production defaults).
         */
        SpotifyClient(SendFn InSend, SpotifyEndpoints InEndpoints = {});

        // --- Authorization ---
        /** @brief True for a 32-character lower-case hex Spotify client id. */
        static bool IsValidClientId(const std::string& ClientId);
        /** @brief The `https://accounts.spotify.com/authorize?...` URL to open in the browser. */
        std::string BuildAuthorizeUrl(const std::string& ClientId, const std::string& RedirectUri, const std::string& Challenge, const std::string& State) const;
        /**
         * @brief Exchanges the code from the redirect for tokens (authorization_code + code_verifier).
         * On success the client is signed in and OnRefreshToken receives the refresh token.
         */
        Result<void> ExchangeCode(const std::string& ClientId, const std::string& Code, const std::string& RedirectUri, const std::string& Verifier,
                                  const std::stop_token& Token);
        /** @brief Signs in from a stored refresh token (the access token is fetched on first use). */
        void SetCredentials(const std::string& ClientId, const std::string& RefreshToken);
        /** @brief Forgets every token (wiped from memory). */
        void Clear();
        /** @brief A refresh token is loaded. */
        bool HasCredentials() const;
        /** @brief Called (on the calling thread) whenever Spotify hands out a new refresh token. */
        void SetRefreshTokenCallback(std::function<void(const std::string&)> Callback);

        // --- Read ---
        Result<SpotifyProfile> GetMe(const std::stop_token& Token);
        /**
         * @brief Every Liked Song, newest first. Progress gets (read, total).
         * @param OutComplete Set to false when the read stopped before the last page (the sanity
         *        cap, the page limit, or a `next` link off the API host). The sync never removes
         *        anything on the strength of an incomplete read.
         */
        Result<std::vector<SourceTrack>> GetSavedTracks(const std::stop_token& Token, const std::function<void(int, int)>& Progress = {}, bool* OutComplete = nullptr);
        /** @brief Total and the newest 50 Liked Songs (one request). */
        Result<SpotifyLikedHead> GetSavedTracksHead(const std::stop_token& Token);
        /** @brief The user's playlists (headers only: id, name, owner check, snapshot, total). */
        Result<std::vector<SourcePlaylist>> GetPlaylists(const std::string& SelfUserId, const std::stop_token& Token);
        /** @brief Fills a playlist header's tracks (bItemsReadable false when Spotify refuses: not owned). */
        Result<void> GetPlaylistItems(SourcePlaylist& InOutPlaylist, const std::stop_token& Token);
        /** @brief One playlist header (snapshot id, total) by id. */
        Result<SourcePlaylist> GetPlaylistHeader(const std::string& PlaylistId, const std::string& SelfUserId, const std::stop_token& Token);
        Result<std::vector<SourceAlbum>> GetSavedAlbums(const std::stop_token& Token);
        Result<std::vector<SourceArtist>> GetFollowedArtists(const std::stop_token& Token);
        /** @brief Track search (at most 10 results: the development-mode limit). */
        Result<std::vector<SourceTrack>> SearchTracks(const std::string& Query, const std::stop_token& Token);

        // --- Write (sync only) ---
        Result<void> SaveTracks(const std::vector<std::string>& TrackIds, const std::stop_token& Token);
        Result<void> RemoveSavedTracks(const std::vector<std::string>& TrackIds, const std::stop_token& Token);
        Result<void> AddToPlaylist(const std::string& PlaylistId, const std::vector<std::string>& TrackIds, const std::stop_token& Token);
        Result<void> RemoveFromPlaylist(const std::string& PlaylistId, const std::vector<std::string>& TrackIds, const std::stop_token& Token);

        // --- Parsing (pure, public for tests) ---
        /** @brief A Spotify track object; nullopt-equivalent (empty Id and Title) for episodes, local files and junk. */
        static SourceTrack ParseTrack(const nlohmann::json& Object);
        /** @brief A paging object's items (saved tracks or playlist items: `track` or the 2026 `item` key). Skipped counts episodes/local files. */
        static std::vector<SourceTrack> ParseTrackPage(const nlohmann::json& Page, int& OutSkipped);
        /** @brief Requests sent so far (tests bound traffic). */
        std::uint64_t GetRequestCount() const { return RequestCount.load(); }

    private:
        /** One API call with auth, refresh-on-401 and 429 handling. Url is ApiBase-relative ("/me") or an absolute `next` URL. */
        Result<nlohmann::json> Call(HttpMethod Method, const std::string& Url, const std::string& Body, const std::stop_token& Token);
        /** Gets a new access token from the refresh token. Caller does not hold TokenMutex. */
        Result<void> RefreshAccess(const std::stop_token& Token);
        /** Posts to the token endpoint and takes the tokens from the answer. */
        Result<void> TokenRequest(const std::string& Form, const std::stop_token& Token);
        /**
         * Follows `next` pages of a paging object at Path, calling Take for each page; stops at MaxItems.
         * OutComplete (optional) is false when it stopped while Spotify still offered a next page.
         */
        Result<void> Paginate(const std::string& Path, int MaxItems, const std::function<int(const nlohmann::json&)>& Take, const std::stop_token& Token,
                              const char* Envelope = nullptr, bool* OutComplete = nullptr);

        /** Transport. */
        SendFn Send;
        /** Hosts. */
        SpotifyEndpoints Endpoints;
        /** Own throttle (burst 4, 2 per second, up to 250 ms jitter). */
        RateLimiter Limiter{4, 2.0, std::chrono::milliseconds{250}};
        /** Guards the token fields and the callback. */
        mutable std::mutex TokenMutex;
        /** Public client id (not a secret). */
        std::string ClientId;
        /** Secret: never logged or handed out. */
        std::string RefreshToken;
        /** Secret: never logged or handed out. */
        std::string AccessToken;
        /** When AccessToken stops working (60 s early). */
        std::chrono::steady_clock::time_point AccessExpiry{};
        /** New-refresh-token hook. */
        std::function<void(const std::string&)> OnRefreshToken;
        /** Requests sent. */
        std::atomic<std::uint64_t> RequestCount{0};
    };
} // namespace unsignedhx
