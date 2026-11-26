#pragma once

#include <functional>
#include <optional>
#include <stop_token>
#include <string>

#include <nlohmann/json.hpp>

#include "engine/Public/Lyrics/LyricsProvider.h"

namespace unsignedhx::Lyrics {

    /**
     * @brief Reads YouTube Music's line-timed lyrics from a lyrics `browse` answer (8.1.1).
     *
     * The shape (`contents.elementRenderer.newElement.type.componentType.model.timedLyricsModel
     * .lyricsData`) is what the ANDROID_MUSIC client gets (ADR-0041): `timedLyricsData[]` with
     * `lyricLine` and `cueRange.{start,end}TimeMilliseconds` (decimal strings), and
     * `sourceMessage` ("Source: Musixmatch"). `♪` cues are instrumental markers.
     *
     * Untrusted: entries with a missing or non-numeric time are skipped, times have at most
     * nine digits and are clamped, the entry count is capped (Limits::MaxLines), text is
     * sanitised. Never throws.
     * @param Response The browse answer.
     * @param TrackDurationMs For the last line's end; 0 if unknown.
     * @return A synced document with Attribution set, or nullopt if the answer has no timed lyrics.
     */
    std::optional<Document> ParseYtmTimedLyrics(const nlohmann::json& Response, std::int64_t TrackDurationMs);

    /**
     * @brief Provider (a) of the chain: YouTube Music's own timed lyrics.
     *
     * Needs the track's lyrics browse id (TrackQuery::LyricsBrowseId). The request itself is
     * injected (the engine wires MusicApi::GetTimedLyrics, which goes through the InnerTube
     * RateLimiter), so tests need no network.
     */
    class YtmTimedProvider final : public ILyricsProvider {
    public:
        /** Fetches and parses the timed lyrics page; nullopt when the page has none. */
        using FetchFn = std::function<Result<std::optional<Document>>(const std::string& LyricsBrowseId, std::int64_t TrackDurationMs, const std::stop_token& Token)>;

        /** @param InFetch The request (MusicApi::GetTimedLyrics in the engine). */
        explicit YtmTimedProvider(FetchFn InFetch);

        /** @brief "ytm-timed". */
        const char* GetName() const override { return "ytm-timed"; }

        /** @brief Timed lyrics at Confidence::YtmTimed, or nullopt (no browse id, no timed lyrics). */
        Result<std::optional<ProviderAnswer>> Fetch(const TrackQuery& Query, const std::stop_token& Token) override;

        /** @brief True for a plausible lyrics browse id: "MPLYt" plus up to 59 of [A-Za-z0-9_-]. */
        static bool IsLyricsBrowseId(const std::string& Id);

    private:
        /** The injected request. */
        FetchFn FetchTimed;
    };

} // namespace unsignedhx::Lyrics
