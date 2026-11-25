#pragma once
#include <optional>
#include <string>

#include <nlohmann/json_fwd.hpp>

#include "engine/Public/Model/Models.h"

namespace unsignedhx::Renderers {
    /**
     * @brief Parsers for the shared building blocks of every YTM page.
     *
     * InnerTube pages are trees of "renderers". The same few repeat everywhere:
     * - musicResponsiveListItemRenderer → a row (song in a list, or a search result)
     * - musicTwoRowItemRenderer         → a card (album/playlist/artist tile)
     * - musicCarouselShelfRenderer      → a titled horizontal row of cards
     * - musicShelfRenderer / musicPlaylistShelfRenderer → a titled vertical list
     * - gridRenderer                    → a grid of cards
     * - sectionListRenderer             → the page body: a list of the above
     *
     * Missing *required* fields are reported via Nav::ReportDrift. Missing optional fields
     * are silently defaulted.
     *
     * @see docs/engine/INNERTUBE.md (parser map)
     */

    /** @brief A list row as a Track (songs/videos). nullopt if the row isn't playable-track shaped. */
    std::optional<Track> ParseListItemAsTrack(const nlohmann::json& Renderer);

    /** @brief A list row as a Card (search results for albums/artists/playlists, library rows). */
    std::optional<Card> ParseListItemAsCard(const nlohmann::json& Renderer);

    /** @brief A two-row tile as a Card. */
    std::optional<Card> ParseTwoRowItem(const nlohmann::json& Renderer);

    /** @brief Any shelf-like renderer wrapper (`{"musicShelfRenderer":{...}}` etc.) → Shelf. */
    std::optional<Shelf> ParseShelf(const nlohmann::json& Wrapper);

    /**
     * @brief A `sectionListRenderer` (the body of most pages) → ShelfPage, including chips and continuation.
     * @param SectionList The renderer object itself (not the wrapper).
     */
    ShelfPage ParseSectionList(const nlohmann::json& SectionList);

    /** @brief Item kind from a navigation endpoint (page type / music video type / id prefix). */
    ItemKind KindFromEndpoint(const nlohmann::json* Endpoint);

    /** @brief Continuation token from a renderer, in either the legacy or the continuationItemRenderer form. */
    std::string ContinuationToken(const nlohmann::json& Renderer);

    /** @brief Locates the sectionListRenderer of a browse/search response (tabs, two-column or plain). */
    const nlohmann::json* FindSectionList(const nlohmann::json& Response);
} // namespace unsignedhx::Renderers
