#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

#include "engine/Public/Core/RateLimiter.h"
#include "engine/Public/Lyrics/LyricsProvider.h"
#include "engine/Public/Net/HttpClient.h"

namespace unsignedhx::Lyrics {

    /**
     * @brief Provider (b) of the chain: LRCLIB, a free public lyrics database (8.1.2, ADR-0042).
     *
     * 1. `GET https://lrclib.net/api/get?track_name&artist_name&album_name&duration`: the
     *    server matches all four (duration within ±2 s). Needs a known duration.
     * 2. On a 404 (or an unknown duration), `GET /api/search?track_name&artist_name` and score
     *    every candidate here: same title (or one contains the other), the artist contained in
     *    theirs, duration within DurationToleranceMs.
     *
     * Security (docs/SECURITY.md, M8): LRCLIB is a third party, so its answers are hostile data.
     * - Every URL is built here for host `lrclib.net` (https); redirects are not followed.
     * - Responses are capped (MaxGetBytes / MaxSearchBytes) and parsed with ParseJson (depth 16)
     *   and type-checked access only: nothing in here can throw.
     * - Only title, artist, album and duration are sent, with a generic `Unrecorded/<version>`
     *   User-Agent. No cookies, no account, no machine data.
     * - The user can turn it off (`lyrics.lrclib`, Engine::SetLrclibEnabled): then nothing is sent.
     * - Its own RateLimiter (burst 2, 1 request/s): at most two requests per track anyway.
     *
     * @note Thread-safe.
     */
    class LrclibProvider final : public ILyricsProvider {
    public:
        /** Sends one request (HttpClient::Send in the engine; a fake in tests). */
        using SendFn = std::function<Result<HttpResponse>(const HttpRequest& Request, const std::stop_token& Token)>;

        /** Duration match tolerance for search candidates (and a sanity check on /api/get). */
        static constexpr std::int64_t DurationToleranceMs = 2'000;
        /** `/api/get` answers one record. */
        static constexpr std::size_t MaxGetBytes = 512 * 1024;
        /** `/api/search` answers up to 20 records with full lyrics. */
        static constexpr std::size_t MaxSearchBytes = 2 * 1024 * 1024;
        /** Search candidates looked at. */
        static constexpr std::size_t MaxCandidates = 50;
        /** Query parameters are cut to this many bytes before encoding. */
        static constexpr std::size_t MaxParamBytes = 256;

        /**
         * @param InSend The transport.
         * @param bInEnabled Initial state of the `lyrics.lrclib` setting.
         */
        explicit LrclibProvider(SendFn InSend, bool bInEnabled = true);

        /** @brief "lrclib". */
        const char* GetName() const override { return "lrclib"; }

        /** @brief Turns the provider on or off (the `lyrics.lrclib` setting). Off: Fetch sends nothing. */
        void SetEnabled(bool bInEnabled) { bEnabled.store(bInEnabled); }
        /** @brief Current state of the setting. */
        bool IsEnabled() const { return bEnabled.load(); }

        /** @brief get, then search on a miss. nullopt when disabled, without title/artist, or with no match. */
        Result<std::optional<ProviderAnswer>> Fetch(const TrackQuery& Query, const std::stop_token& Token) override;

        // --- Pure helpers, public for tests ---
        /** @brief `https://lrclib.net/api/get?...` (duration in whole seconds, rounded). */
        static std::string BuildGetUrl(const TrackQuery& Query);
        /** @brief `https://lrclib.net/api/search?...`. */
        static std::string BuildSearchUrl(const TrackQuery& Query);
        /** @brief RFC 3986 percent-encoding of everything but unreserved characters. */
        static std::string UrlEncode(std::string_view Text);
        /**
         * @brief Folds a title or artist for matching: ASCII lower case, `(...)` and `[...]` parts
         *        removed (feat., remaster notes), punctuation and spacing collapsed to one space.
         */
        static std::string NormaliseForMatch(std::string_view Text);
        /** @brief Reads an `/api/get` body. nullopt: unusable, instrumental, or a duration mismatch. */
        static std::optional<ProviderAnswer> ParseGetResponse(std::string_view Body, const TrackQuery& Query);
        /** @brief Scores an `/api/search` body and returns the best candidate at or above Confidence::Minimum. */
        static std::optional<ProviderAnswer> ParseSearchResponse(std::string_view Body, const TrackQuery& Query);

    private:
        /** One GET with the pinned host's settings (no redirects, size cap, timeout, User-Agent). */
        Result<HttpResponse> Get(const std::string& Url, std::size_t MaxBytes, const std::stop_token& Token);

        /** The transport. */
        SendFn Send;
        /** Politeness throttle for the third-party API. */
        RateLimiter Limiter{2, 1.0};
        /** The `lyrics.lrclib` setting. */
        std::atomic<bool> bEnabled{true};
    };

} // namespace unsignedhx::Lyrics
