#pragma once
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    class HttpClient;
    class InnerTubeClient;
    class CipherSolver;
    struct ClientProfile;

    /** @brief User-facing audio quality setting (plan 3.4.1). */
    enum class AudioQuality {
        /** Best available: 256k AAC (itag 141, Premium) if offered, else 128k. */
        Auto,
        /** 128k AAC (itag 140). */
        Normal,
        /** ~48k HE-AAC (itag 139) where offered, else 128k. */
        Low,
        /**
         * v22: 256k AAC (itag 141) if offered, else 128k. The same formats as Auto, but an explicit
         * choice, so Android's Data Saver doesn't cap it at Normal (NetworkPolicy.h, ADR-0342).
         */
        High,
    };

    /** @brief One audio format from `/player` streamingData.adaptiveFormats. */
    struct AudioFormat {
        /** YouTube format id (140 = AAC 128k, 141 = AAC 256k, 251 = Opus, ...). */
        int Itag = 0;
        /** e.g. `audio/mp4; codecs="mp4a.40.2"`. */
        std::string MimeType;
        /** Average bitrate in bits per second. */
        int Bitrate = 0;
        /** Byte length of the stream (0 if YouTube omitted it). */
        std::uint64_t ContentLength = 0;
        /** Direct URL, if YouTube sent one (still needs the n transform). */
        std::string Url;
        /** Raw `signatureCipher` query string, if the URL is ciphered. */
        std::string SignatureCipher;
    };

    /** @brief `/player` playbackTracking URLs (plan 3.1.3), used by PlaybackReporter (4.9). Untrusted. */
    struct PlaybackTracking {
        /** `videostatsPlaybackUrl.baseUrl`: "playback started" (adds the play to history). */
        std::string PlaybackUrl;
        /** `videostatsWatchtimeUrl.baseUrl`: watched segments (feeds recommendations). */
        std::string WatchtimeUrl;
    };

    /** @brief The parts of a `/player` response the resolver needs. */
    struct PlayerInfo {
        /** `playabilityStatus.status` (OK, UNPLAYABLE, LOGIN_REQUIRED, ERROR, ...). */
        std::string Status;
        /** Human-readable reason when not OK. */
        std::string Reason;
        /** Audio-only adaptive formats. */
        std::vector<AudioFormat> AudioFormats;
        /** True when YouTube offered a SABR streaming URL. */
        bool bHasSabr = false;
        /** `playerConfig.audioConfig.loudnessDb`, if present. */
        std::optional<double> LoudnessDb;
        /** Track length in seconds (`videoDetails.lengthSeconds`). */
        int LengthSeconds = 0;
        /** Stats URLs (empty when YouTube sent none). */
        PlaybackTracking Tracking;
    };

    /** @brief A playable stream URL plus what the player needs to know about it. */
    struct ResolvedStream {
        /** Fully deciphered, n-transformed googlevideo URL. */
        std::string Url;
        /** The chosen format. */
        int Itag = 0;
        /** MIME type of the chosen format. */
        std::string MimeType;
        /** Total bytes (from contentLength or the URL's clen). */
        std::uint64_t ContentLength = 0;
        /** Unix time at which the URL expires (`expire` parameter; 0 if unknown). */
        std::int64_t ExpiresAtUnix = 0;
        /** Loudness of the track relative to YouTube's target (for normalisation). */
        std::optional<double> LoudnessDb;
        /** InnerTube client that produced the URL (WEB_REMIX, ANDROID_VR, ...). */
        std::string ClientName;
        /** Stats URLs for PlaybackReporter. */
        PlaybackTracking Tracking;
        /** Track length in seconds (0 if unknown). */
        int LengthSeconds = 0;
    };

    /** @brief Pure helpers for googlevideo URLs and `/player` JSON (unit-tested offline). */
    namespace StreamParsing {
        /** @brief Percent-decodes a query component ('+' becomes a space). */
        std::string UrlDecode(std::string_view Text);
        /** @brief Percent-encodes everything except unreserved characters. */
        std::string UrlEncode(std::string_view Text);
        /** @brief Splits `a=1&b=2` into decoded key/value pairs. */
        std::map<std::string, std::string> ParseQuery(std::string_view Query);
        /** @brief Value of a query parameter in a URL, or empty. */
        std::string GetQueryParam(std::string_view Url, std::string_view Name);
        /** @brief Returns Url with Name set to Value (replacing it, or appending it). */
        std::string SetQueryParam(std::string_view Url, std::string_view Name, std::string_view Value);
        /**
         * @brief Adds the client identity (`c`, `cver`, `cplayer=UNIPLAYER`) to both stats URLs.
         *
         * `/player` returns them without it (`ns=yt`) and the web player adds it when pinging;
         * without `c=WEB_REMIX` a play is credited to YouTube, not YouTube Music history.
         * @param Tracking The baseUrls from `/player`; empty URLs stay empty.
         * @param ClientName Client that resolved the stream (e.g. WEB_REMIX).
         * @param ClientVersion Its version; omitted from the URL when empty.
         */
        PlaybackTracking AttributeTracking(const PlaybackTracking& Tracking, std::string_view ClientName, std::string_view ClientVersion);
        /** @brief Reads `signatureTimestamp` from player base.js (0 if missing). */
        int ExtractSignatureTimestamp(std::string_view BaseJs);
        /** @brief Extracts PlayerInfo from a `/player` response. Never throws. */
        PlayerInfo ParsePlayerResponse(const nlohmann::json& Response);
        /**
         * @brief Maps a non-OK playability status to an error.
         * @return std::nullopt for OK.
         */
        std::optional<Error> MapPlayability(const PlayerInfo& Info);
        /**
         * @brief Chooses the format to play. Only AAC-in-MP4 (Media Foundation, ADR-0014).
         * @return nullptr if no playable format is offered.
         */
        const AudioFormat* SelectFormat(const std::vector<AudioFormat>& Formats, AudioQuality Quality);
    } // namespace StreamParsing

    /**
     * @brief Turns a videoId into a playable audio URL (plan 3.1, 3.2.1, 3.4, 3.5.1, 3.6).
     *
     * Tries each client of GetStrategyChain() in turn (stopping early on errors no other client
     * would change, like RegionRestricted). Per WEB_REMIX attempt:
     * 1. Make sure the cipher solver has the current player: base.js is downloaded once per
     *    player id (the preprocessed form is cached by CipherSolver), and its
     *    signatureTimestamp is cached next to it.
     * 2. `/player` with that signatureTimestamp (through InnerTubeClient, so rate-limited).
     * 3. Map playability, select a format, decipher `s` and transform `n` in one sandbox call.
     *
     * @note Blocking; call from a TaskPool thread, never the GUI or audio thread.
     * @see CipherSolver, RangeFetcher (its UrlRefresher calls Resolve again on 403/expiry)
     */
    class StreamResolver {
    public:
        /**
         * @param InHttp Used for the base.js download only.
         * @param InClient InnerTube client (rate-limited `/player` calls).
         * @param InSolver Cipher/n solver (runs inside the JS sandbox).
         * @param InCacheDir Folder for per-player signatureTimestamp files.
         */
        StreamResolver(HttpClient& InHttp, InnerTubeClient& InClient, CipherSolver& InSolver, std::filesystem::path InCacheDir);

        /** @brief Resolves a playable stream for VideoId. */
        Result<ResolvedStream> Resolve(const std::string& VideoId, AudioQuality Quality = AudioQuality::Auto);

        /**
         * @brief Only the stats URLs for VideoId: one WEB_REMIX `/player` call, no format
         *        selection and no cipher work. Used to report plays that come from the cache, which
         *        never resolve a stream but still belong in YouTube Music history.
         * @return The attributed tracking URLs; an error if the track isn't playable or YouTube
         *         sent no playback URL.
         */
        Result<PlaybackTracking> FetchTracking(const std::string& VideoId);

        /**
         * @brief Clients tried in order (plan 3.1.1). nullptr = default WEB_REMIX.
         * @note Signed in: WEB_REMIX only. Signed out: WEB_REMIX, then ANDROID_VR (ADR-0017).
         */
        std::vector<const ClientProfile*> GetStrategyChain() const;

    private:
        /** One attempt through one client (nullptr = WEB_REMIX). */
        Result<ResolvedStream> ResolveAs(const ClientProfile* Profile, const std::string& VideoId, AudioQuality Quality);
        Result<int> EnsurePlayer(const std::string& PlayerId, const std::string& PlayerJsUrl);

        /** base.js download. */
        HttpClient& Http;
        /** `/player` requests. */
        InnerTubeClient& Client;
        /** sig/n solver. */
        CipherSolver& Solver;
        /** Where `<playerId>.sts` files live. */
        std::filesystem::path CacheDir;
        /** signatureTimestamp per player id. */
        std::map<std::string, int> SignatureTimestamps;
        /** Serialises player preparation. */
        std::mutex Mutex;
    };
} // namespace unsignedhx
