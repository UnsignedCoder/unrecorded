#include "engine/Public/InnerTube/Parsers/Renderers.h"

#include <nlohmann/json.hpp>

#include "engine/Public/InnerTube/Parsers/Nav.h"

namespace unsignedhx::Renderers {

using nlohmann::json;

namespace {
    const json* FlexColumnText(const json& Item, const int Column) {
        return Nav::Find(Item, {"flexColumns", Column, "musicResponsiveListItemFlexColumnRenderer", "text"});
    }

    std::string PageType(const json* Endpoint) {
        if (!Endpoint) {
            return {};
        }
        return Nav::String(*Endpoint, {"browseEndpoint", "browseEndpointContextSupportedConfigs", "browseEndpointContextMusicConfig", "pageType"});
    }

    bool HasExplicitBadge(const json& Item, const char* BadgesKey) {
        const json* Badges = Nav::Find(Item, {BadgesKey});
        if (!Badges || !Badges->is_array()) {
            return false;
        }
        for (const auto& Badge : *Badges) {
            if (Nav::String(Badge, {"musicInlineBadgeRenderer", "icon", "iconType"}) == "MUSIC_EXPLICIT_BADGE") {
                return true;
            }
        }
        return false;
    }

    /**
     * Splits a subtitle/byline run list into linked artists and album, and collects plain-text
     * parts (year, type, view counts) in order.
     */
    void ClassifyRuns(const json* TextNode, std::vector<ArtistRef>& OutArtists, AlbumRef* OutAlbum, std::vector<std::string>* OutPlain) {
        const json* Runs = TextNode ? Nav::Find(*TextNode, {"runs"}) : nullptr;
        if (!Runs || !Runs->is_array()) {
            return;
        }
        for (const auto& Run : *Runs) {
            const std::string Text = Run.value("text", "");
            if (Text.empty() || Text == " • " || Text == " & " || Text == ", ") {
                continue;
            }
            const json* Endpoint = Nav::Find(Run, {"navigationEndpoint"});
            const std::string BrowseId = Endpoint ? Nav::String(*Endpoint, {"browseEndpoint", "browseId"}) : "";
            const std::string Type = PageType(Endpoint);
            if (Type == "MUSIC_PAGE_TYPE_ARTIST" || Type == "MUSIC_PAGE_TYPE_USER_CHANNEL" || BrowseId.starts_with("UC")) {
                OutArtists.push_back({BrowseId, Text});
            } else if (OutAlbum && (Type == "MUSIC_PAGE_TYPE_ALBUM" || BrowseId.starts_with("MPRE"))) {
                *OutAlbum = {BrowseId, Text};
            } else if (OutPlain) {
                OutPlain->push_back(Text);
            }
        }
    }

    /** Library add/remove and "Remove from history" feedback tokens from a row's menu. */
    void ReadFeedbackTokens(const json& Item, Track& Out) {
        const json* Items = Nav::Find(Item, {"menu", "menuRenderer", "items"});
        if (!Items || !Items->is_array()) {
            return;
        }
        for (const auto& Entry : *Items) {
            if (const json* Service = Nav::Find(Entry, {"menuServiceItemRenderer"})) {
                // Only history rows carry this item; the token removes that one history entry.
                if (Nav::String(*Service, {"icon", "iconType"}) == "REMOVE_FROM_HISTORY") {
                    Out.FeedbackHistoryRemoveToken = Nav::String(*Service, {"serviceEndpoint", "feedbackEndpoint", "feedbackToken"});
                }
                continue;
            }
            const json* Toggle = Nav::Find(Entry, {"toggleMenuServiceItemRenderer"});
            if (!Toggle) {
                continue;
            }
            const std::string Icon = Nav::String(*Toggle, {"defaultIcon", "iconType"});
            const std::string DefaultToken = Nav::String(*Toggle, {"defaultServiceEndpoint", "feedbackEndpoint", "feedbackToken"});
            const std::string ToggledToken = Nav::String(*Toggle, {"toggledServiceEndpoint", "feedbackEndpoint", "feedbackToken"});
            if (Icon == "LIBRARY_ADD" || Icon == "BOOKMARK_BORDER") {
                Out.FeedbackAddToken = DefaultToken;
                Out.FeedbackRemoveToken = ToggledToken;
            } else if (Icon == "LIBRARY_SAVED" || Icon == "LIBRARY_REMOVE" || Icon == "BOOKMARK") {
                Out.FeedbackRemoveToken = DefaultToken;
                Out.FeedbackAddToken = ToggledToken;
            }
        }
    }

    LikeStatus ReadLikeStatus(const json& Item) {
        const json* Buttons = Nav::Find(Item, {"menu", "menuRenderer", "topLevelButtons"});
        if (Buttons && Buttons->is_array()) {
            for (const auto& Button : *Buttons) {
                const std::string Status = Nav::String(Button, {"likeButtonRenderer", "likeStatus"});
                if (Status == "LIKE") { return LikeStatus::Like; }
                if (Status == "DISLIKE") { return LikeStatus::Dislike; }
            }
        }
        return LikeStatus::Indifferent;
    }
} // namespace

ItemKind KindFromEndpoint(const json* Endpoint) {
    if (!Endpoint) {
        return ItemKind::Unknown;
    }
    if (Endpoint->contains("watchEndpoint")) {
        const std::string Type = Nav::String(*Endpoint, {"watchEndpoint", "watchEndpointMusicSupportedConfigs", "watchEndpointMusicConfig", "musicVideoType"});
        if (Type == "MUSIC_VIDEO_TYPE_OMV" || Type == "MUSIC_VIDEO_TYPE_UGC") { return ItemKind::Video; }
        if (Type == "MUSIC_VIDEO_TYPE_PODCAST_EPISODE") { return ItemKind::Episode; }
        return ItemKind::Song;
    }
    const std::string Type = PageType(Endpoint);
    const std::string BrowseId = Nav::String(*Endpoint, {"browseEndpoint", "browseId"});
    if (Type == "MUSIC_PAGE_TYPE_ALBUM" || BrowseId.starts_with("MPRE")) { return ItemKind::Album; }
    if (Type == "MUSIC_PAGE_TYPE_ARTIST" || Type == "MUSIC_PAGE_TYPE_USER_CHANNEL" || BrowseId.starts_with("UC")) { return ItemKind::Artist; }
    if (Type == "MUSIC_PAGE_TYPE_PLAYLIST" || BrowseId.starts_with("VL")) { return ItemKind::Playlist; }
    if (Type == "MUSIC_PAGE_TYPE_PODCAST_SHOW_DETAIL_PAGE") { return ItemKind::Podcast; }
    if (Type == "MUSIC_PAGE_TYPE_NON_MUSIC_AUDIO_TRACK_PAGE") { return ItemKind::Episode; }
    if (BrowseId.starts_with("FEmusic_moods_and_genres")) { return ItemKind::Mood; }
    return ItemKind::Unknown;
}

std::optional<Track> ParseListItemAsTrack(const json& Item) {
    Track Out;
    const json* TitleText = FlexColumnText(Item, 0);
    Out.Title = Nav::Text(TitleText);

    // videoId: playlistItemData first (playlists), then the title link, then the play-button overlay.
    Out.VideoId = Nav::String(Item, {"playlistItemData", "videoId"});
    Out.SetVideoId = Nav::String(Item, {"playlistItemData", "playlistSetVideoId"});
    if (Out.VideoId.empty() && TitleText) {
        Out.VideoId = Nav::String(*TitleText, {"runs", 0, "navigationEndpoint", "watchEndpoint", "videoId"});
    }
    if (Out.VideoId.empty()) {
        Out.VideoId = Nav::String(Item, {"overlay", "musicItemThumbnailOverlayRenderer", "content", "musicPlayButtonRenderer",
                                         "playNavigationEndpoint", "watchEndpoint", "videoId"});
    }
    if (Out.VideoId.empty()) {
        return std::nullopt; // not a playable row (album/artist result, or a greyed-out deleted video)
    }

    // Column 1 holds artists (and in search results: type, album, plays, duration); column 2 often the album.
    std::vector<std::string> Plain;
    ClassifyRuns(FlexColumnText(Item, 1), Out.Artists, &Out.Album, &Plain);
    std::vector<ArtistRef> Ignored;
    ClassifyRuns(FlexColumnText(Item, 2), Ignored, &Out.Album, nullptr);
    if (Out.Artists.empty() && !Plain.empty()) {
        // Unlinked credit (e.g. "Various Artists"), or a search row starting with "Song"/"Video".
        const std::string& First = Plain.front();
        if (First != "Song" && First != "Video" && First != "Episode" && Nav::ParseDuration(First) == 0) {
            Out.Artists.push_back({"", First});
        }
    }

    // Duration: fixed column (lists), or a trailing m:ss plain run (search results).
    const json* Fixed = Nav::Find(Item, {"fixedColumns", 0, "musicResponsiveListItemFixedColumnRenderer", "text"});
    Out.DurationLabel = Nav::Text(Fixed);
    if (Out.DurationLabel.empty()) {
        for (auto It = Plain.rbegin(); It != Plain.rend(); ++It) {
            if (Nav::ParseDuration(*It) > 0) {
                Out.DurationLabel = *It;
                break;
            }
        }
    }
    Out.DurationSeconds = Nav::ParseDuration(Out.DurationLabel);
    Out.ThumbnailUrl = Nav::BestThumbnail(Nav::Find(Item, {"thumbnail"}));
    Out.bExplicit = HasExplicitBadge(Item, "badges");
    Out.bIsAvailable = Nav::String(Item, {"musicItemRendererDisplayPolicy"}) != "MUSIC_ITEM_RENDERER_DISPLAY_POLICY_GREY_OUT";
    Out.Like = ReadLikeStatus(Item);
    ReadFeedbackTokens(Item, Out);

    if (Out.Title.empty()) {
        Nav::ReportDrift("ListItem.title");
    }
    return Out;
}

std::optional<Card> ParseListItemAsCard(const json& Item) {
    Card Out;
    const json* TitleText = FlexColumnText(Item, 0);
    Out.Title = Nav::Text(TitleText);
    const json* Endpoint = Nav::Find(Item, {"navigationEndpoint"});
    if (!Endpoint && TitleText) {
        Endpoint = Nav::Find(*TitleText, {"runs", 0, "navigationEndpoint"});
    }
    Out.Kind = KindFromEndpoint(Endpoint);
    if (Endpoint) {
        Out.BrowseId = Nav::String(*Endpoint, {"browseEndpoint", "browseId"});
        Out.VideoId = Nav::String(*Endpoint, {"watchEndpoint", "videoId"});
        Out.PlaylistId = Nav::String(*Endpoint, {"watchEndpoint", "playlistId"});
    }
    std::vector<std::string> Plain;
    ClassifyRuns(FlexColumnText(Item, 1), Out.Artists, nullptr, &Plain);
    Out.Subtitle = Nav::Text(FlexColumnText(Item, 1));
    Out.ThumbnailUrl = Nav::BestThumbnail(Nav::Find(Item, {"thumbnail"}));
    Out.bExplicit = HasExplicitBadge(Item, "badges");
    if (Out.Title.empty() || (Out.BrowseId.empty() && Out.VideoId.empty())) {
        return std::nullopt;
    }
    return Out;
}

std::optional<Card> ParseTwoRowItem(const json& Item) {
    Card Out;
    Out.Title = Nav::Text(Nav::Find(Item, {"title"}));
    const json* Endpoint = Nav::Find(Item, {"navigationEndpoint"});
    if (!Endpoint) {
        Endpoint = Nav::Find(Item, {"title", "runs", 0, "navigationEndpoint"});
    }
    Out.Kind = KindFromEndpoint(Endpoint);
    if (Endpoint) {
        Out.BrowseId = Nav::String(*Endpoint, {"browseEndpoint", "browseId"});
        Out.VideoId = Nav::String(*Endpoint, {"watchEndpoint", "videoId"});
        Out.PlaylistId = Nav::String(*Endpoint, {"watchEndpoint", "playlistId"});
    }
    const json* Subtitle = Nav::Find(Item, {"subtitle"});
    Out.Subtitle = Nav::Text(Subtitle);
    std::vector<std::string> Plain;
    ClassifyRuns(Subtitle, Out.Artists, nullptr, &Plain);
    for (const std::string& Part : Plain) {
        if (Part.size() == 4 && Part.find_first_not_of("0123456789") == std::string::npos) {
            Out.Year = Part;
        }
    }
    if (Out.Kind == ItemKind::Album && !Plain.empty() && (Plain.front() == "Single" || Plain.front() == "EP")) {
        Out.Kind = ItemKind::Single;
    }
    Out.ThumbnailUrl = Nav::BestThumbnail(Nav::Find(Item, {"thumbnailRenderer"}));
    Out.bExplicit = HasExplicitBadge(Item, "subtitleBadges");
    if (Out.Title.empty()) {
        Nav::ReportDrift("TwoRowItem.title");
        return std::nullopt;
    }
    return Out;
}

std::string ContinuationToken(const json& Renderer) {
    if (std::string Token = Nav::String(Renderer, {"continuations", 0, "nextContinuationData", "continuation"}); !Token.empty()) {
        return Token;
    }
    // Newer form: the last content item is a continuationItemRenderer.
    for (const char* Key : {"contents", "items"}) {
        if (const json* Items = Nav::Find(Renderer, {Key}); Items && Items->is_array() && !Items->empty()) {
            const json* Endpoint = Nav::Find(Items->back(), {"continuationItemRenderer", "continuationEndpoint"});
            if (!Endpoint) {
                continue;
            }
            if (std::string Token = Nav::String(*Endpoint, {"continuationCommand", "token"}); !Token.empty()) {
                return Token;
            }
            // Since 2026-11 playlist shelves wrap it in a commandExecutorCommand next to a
            // "Reload for updates" popup: the token is in whichever command is a continuationCommand.
            if (const json* Commands = Nav::Find(*Endpoint, {"commandExecutorCommand", "commands"}); Commands && Commands->is_array()) {
                for (const auto& Command : *Commands) {
                    if (std::string Token = Nav::String(Command, {"continuationCommand", "token"}); !Token.empty()) {
                        return Token;
                    }
                }
            }
        }
    }
    return {};
}

std::optional<Shelf> ParseShelf(const json& Wrapper) {
    const std::string_view Name = Nav::RendererName(Wrapper);
    if (Name.empty()) {
        return std::nullopt;
    }
    const json& R = Wrapper.at(std::string(Name));
    Shelf Out;

    const json* Items = nullptr;
    if (Name == "musicCarouselShelfRenderer") {
        const json* Header = Nav::Find(R, {"header", "musicCarouselShelfBasicHeaderRenderer"});
        if (Header) {
            Out.Title = Nav::Text(Nav::Find(*Header, {"title"}));
            Out.Strapline = Nav::Text(Nav::Find(*Header, {"strapline"}));
            Out.MoreBrowseId = Nav::String(*Header, {"moreContentButton", "buttonRenderer", "navigationEndpoint", "browseEndpoint", "browseId"});
            Out.MoreBrowseParams = Nav::String(*Header, {"moreContentButton", "buttonRenderer", "navigationEndpoint", "browseEndpoint", "params"});
            if (Out.MoreBrowseId.empty()) {
                Out.MoreBrowseId = Nav::String(*Header, {"title", "runs", 0, "navigationEndpoint", "browseEndpoint", "browseId"});
                Out.MoreBrowseParams = Nav::String(*Header, {"title", "runs", 0, "navigationEndpoint", "browseEndpoint", "params"});
            }
        }
        Items = Nav::Find(R, {"contents"});
    } else if (Name == "musicShelfRenderer" || Name == "musicPlaylistShelfRenderer") {
        Out.Title = Nav::Text(Nav::Find(R, {"title"}));
        Out.MoreBrowseId = Nav::String(R, {"bottomEndpoint", "browseEndpoint", "browseId"});
        Out.MoreBrowseParams = Nav::String(R, {"bottomEndpoint", "browseEndpoint", "params"});
        Items = Nav::Find(R, {"contents"});
    } else if (Name == "gridRenderer") {
        Out.Title = Nav::Text(Nav::Find(R, {"header", "gridHeaderRenderer", "title"}));
        Items = Nav::Find(R, {"items"});
    } else if (Name == "musicDescriptionShelfRenderer" || Name == "musicCardShelfRenderer" || Name == "itemSectionRenderer") {
        return std::nullopt; // handled by page-specific parsers (descriptions, top result, messages)
    } else {
        Nav::ReportDrift(std::string("Shelf.unknownRenderer:") + std::string(Name));
        return std::nullopt;
    }

    if (Items && Items->is_array()) {
        for (const auto& Entry : *Items) {
            if (const json* Row = Nav::Find(Entry, {"musicResponsiveListItemRenderer"})) {
                if (auto T = ParseListItemAsTrack(*Row)) {
                    Out.Tracks.push_back(std::move(*T));
                } else if (auto C = ParseListItemAsCard(*Row)) {
                    Out.Cards.push_back(std::move(*C));
                }
            } else if (const json* Tile = Nav::Find(Entry, {"musicTwoRowItemRenderer"})) {
                if (auto C = ParseTwoRowItem(*Tile)) {
                    Out.Cards.push_back(std::move(*C));
                }
            } else if (const json* Nav2 = Nav::Find(Entry, {"musicNavigationButtonRenderer"})) {
                // Mood/genre buttons on Explore.
                Card Mood;
                Mood.Kind = ItemKind::Mood;
                Mood.Title = Nav::Text(Nav::Find(*Nav2, {"buttonText"}));
                Mood.BrowseId = Nav::String(*Nav2, {"clickCommand", "browseEndpoint", "browseId"});
                Mood.BrowseParams = Nav::String(*Nav2, {"clickCommand", "browseEndpoint", "params"}); // needed to open the mood
                if (!Mood.Title.empty()) {
                    Out.Cards.push_back(std::move(Mood));
                }
            }
        }
    }
    Out.ContinuationToken = ContinuationToken(R);
    return Out;
}

ShelfPage ParseSectionList(const json& SectionList) {
    ShelfPage Page;
    if (const json* Contents = Nav::Find(SectionList, {"contents"}); Contents && Contents->is_array()) {
        for (const auto& Wrapper : *Contents) {
            if (auto S = ParseShelf(Wrapper)) {
                Page.Shelves.push_back(std::move(*S));
            }
        }
    }
    if (const json* Chips = Nav::Find(SectionList, {"header", "chipCloudRenderer", "chips"}); Chips && Chips->is_array()) {
        for (const auto& Chip : *Chips) {
            const json* C = Nav::Find(Chip, {"chipCloudChipRenderer"});
            if (!C) {
                continue;
            }
            std::string Params = Nav::String(*C, {"navigationEndpoint", "browseEndpoint", "params"});
            if (Params.empty()) {
                Params = Nav::String(*C, {"navigationEndpoint", "searchEndpoint", "params"});
            }
            Page.Chips.emplace_back(Nav::Text(Nav::Find(*C, {"text"})), std::move(Params));
        }
    }
    Page.ContinuationToken = ContinuationToken(SectionList);
    return Page;
}

const json* FindSectionList(const json& Response) {
    for (const auto& Path : {std::initializer_list<Nav::Step>{"contents", "singleColumnBrowseResultsRenderer", "tabs", 0, "tabRenderer", "content", "sectionListRenderer"},
                             std::initializer_list<Nav::Step>{"contents", "twoColumnBrowseResultsRenderer", "secondaryContents", "sectionListRenderer"},
                             std::initializer_list<Nav::Step>{"contents", "tabbedSearchResultsRenderer", "tabs", 0, "tabRenderer", "content", "sectionListRenderer"},
                             std::initializer_list<Nav::Step>{"contents", "sectionListRenderer"}}) {
        if (const json* Found = Nav::Find(Response, Path)) {
            return Found;
        }
    }
    return nullptr;
}

} // namespace unsignedhx::Renderers
