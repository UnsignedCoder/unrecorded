#pragma once

#include <functional>
#include <optional>
#include <stop_token>
#include <string>

#include "engine/Public/InnerTube/Parsers/Pages.h"
#include "engine/Public/Lyrics/LyricsProvider.h"

namespace unsignedhx::Lyrics {

    /**
     * @brief Plain YouTube Music lyrics as a Document (8.1.3): one unsynced line per text line,
     *        blank lines start verses, Attribution is the page's footer ("Source: LyricFind").
     * @param Plain What Pages::ParseLyrics read.
     */
    Document FromPlainLyrics(const Pages::PlainLyrics& Plain);

    /**
     * @brief Provider (c) of the chain: YouTube Music's plain lyrics. Unsynced, but the right
     *        track and still shareable, so it beats a loose third-party match of plain text.
     *
     * The request is injected (the engine wires MusicApi::GetLyrics, rate-limited).
     */
    class YtmPlainProvider final : public ILyricsProvider {
    public:
        /** Fetches the plain lyrics page; nullopt when the track has none. */
        using FetchFn = std::function<Result<std::optional<Pages::PlainLyrics>>(const std::string& LyricsBrowseId, const std::stop_token& Token)>;

        /** @param InFetch The request (MusicApi::GetLyrics in the engine). */
        explicit YtmPlainProvider(FetchFn InFetch);

        /** @brief "ytm-plain". */
        const char* GetName() const override { return "ytm-plain"; }

        /** @brief Plain lyrics at Confidence::YtmPlain, or nullopt. */
        Result<std::optional<ProviderAnswer>> Fetch(const TrackQuery& Query, const std::stop_token& Token) override;

    private:
        /** The injected request. */
        FetchFn FetchPlain;
    };

} // namespace unsignedhx::Lyrics
