#include "engine/Public/InnerTube/Parsers/Pages.h"

#include <map>

#include <nlohmann/json.hpp>

#include "engine/Public/InnerTube/Parsers/Nav.h"
#include "engine/Public/InnerTube/Parsers/Renderers.h"

namespace unsignedhx::Pages {

using nlohmann::json;

namespace {
    /** The new-style page header (playlist/album/podcast), possibly wrapped for editable playlists. */
    const json* FindResponsiveHeader(const json& Response, bool* OutEditable) {
        const json* First = Nav::Find(Response, {"contents", "twoColumnBrowseResultsRenderer", "tabs", 0, "tabRenderer", "content",
                                                 "sectionListRenderer", "contents", 0});
        if (!First) {
            First = Nav::Find(Response, {"header"});
        }
        if (!First) {
            return nullptr;
        }
        if (const json* Editable = Nav::Find(*First, {"musicEditablePlaylistDetailHeaderRenderer"})) {
            if (OutEditable) { *OutEditable = true; }
            return Nav::Find(*Editable, {"header", "musicResponsiveHeaderRenderer"});
        }
        return Nav::Find(*First, {"musicResponsiveHeaderRenderer"});
    }

    /** Main list of a two-column page (playlist or album tracks). */
    const json* FindSecondaryShelf(const json& Response, const char* RendererName) {
        return Nav::Find(Response, {"contents", "twoColumnBrowseResultsRenderer", "secondaryContents", "sectionListRenderer", "contents", 0, RendererName});
    }

    std::vector<Track> TracksFrom(const json* Items) {
        std::vector<Track> Out;
        if (!Items || !Items->is_array()) {
            return Out;
        }
        for (const auto& Entry : *Items) {
            if (const json* Row = Nav::Find(Entry, {"musicResponsiveListItemRenderer"})) {
                if (auto T = Renderers::ParseListItemAsTrack(*Row)) {
                    Out.push_back(std::move(*T));
                }
            }
        }
        return Out;
    }

    int LeadingNumber(const std::string& Text) {
        int Value = 0;
        bool bAny = false;
        for (const char C : Text) {
            if (C >= '0' && C <= '9') { Value = Value * 10 + (C - '0'); bAny = true; }
            else if (C == ',' || C == '.') { continue; }
            else if (bAny) { break; }
        }
        return Value;
    }

    /** First watch playlist id found anywhere under a node (play/shuffle buttons). Bounded walk. */
    std::string FindWatchPlaylistId(const json& Node, int Depth = 0) {
        if (Depth > 12) {
            return {};
        }
        if (Node.is_object()) {
            for (const char* Key : {"watchPlaylistEndpoint", "watchEndpoint"}) {
                if (const auto It = Node.find(Key); It != Node.end()) {
                    const std::string Id = It->value("playlistId", "");
                    if (!Id.empty()) {
                        return Id;
                    }
                }
            }
            for (const auto& [Key, Value] : Node.items()) {
                if (std::string Id = FindWatchPlaylistId(Value, Depth + 1); !Id.empty()) {
                    return Id;
                }
            }
        } else if (Node.is_array()) {
            for (const auto& Value : Node) {
                if (std::string Id = FindWatchPlaylistId(Value, Depth + 1); !Id.empty()) {
                    return Id;
                }
            }
        }
        return {};
    }

    /** Track count and duration from a header's second subtitle. */
    struct CountAndDuration {
        /** Leading number of the count part ("427 tracks" -> 427). */
        int Count = 0;
        /** Everything after the count ("23 hours"). */
        std::string Duration;
    };

    /**
     * "19 songs • 1 hour", or "2.8k views • 427 tracks • 23 hours" on public playlists: the
     * view count is skipped (it used to be read as the track count), the first remaining part
     * is the count and the rest is the duration.
     */
    CountAndDuration ParseSecondSubtitle(const std::string& Text) {
        const std::string Dot = " \xE2\x80\xA2 ";
        std::vector<std::string> Parts;
        for (std::size_t Start = 0;;) {
            const std::size_t At = Text.find(Dot, Start);
            Parts.push_back(Text.substr(Start, At == std::string::npos ? std::string::npos : At - Start));
            if (At == std::string::npos) {
                break;
            }
            Start = At + Dot.size();
        }
        std::erase_if(Parts, [](const std::string& Part) { return Part.empty() || Part.find("view") != std::string::npos; });
        CountAndDuration Out;
        if (Parts.empty()) {
            return Out;
        }
        Out.Count = LeadingNumber(Parts.front());
        for (std::size_t I = 1; I < Parts.size(); ++I) {
            Out.Duration += (Out.Duration.empty() ? std::string() : Dot) + Parts[I];
        }
        return Out;
    }

    /** A four-digit year run anywhere in a runs array. */
    std::string YearIn(const json* Runs) {
        if (!Runs || !Runs->is_array()) {
            return {};
        }
        for (const auto& Run : *Runs) {
            const std::string Text = Run.value("text", "");
            if (Text.size() == 4 && Text.find_first_not_of("0123456789") == std::string::npos) {
                return Text;
            }
        }
        return {};
    }

    /** True for a 2-letter upper-case ISO country code (or "ZZ", global). */
    bool IsCountryCode(const std::string& Code) {
        return Code.size() == 2 && Code[0] >= 'A' && Code[0] <= 'Z' && Code[1] >= 'A' && Code[1] <= 'Z';
    }

    /**
     * Charts country picker: the options live in a musicSortFilterButtonRenderer menu, and each
     * option's ISO code is the `opaqueToken` of the frameworkUpdates mutation with its entity key.
     */
    void ParseCountryPicker(const json& Response, const json& SectionList, ShelfPage& Page) {
        const json* Contents = Nav::Find(SectionList, {"contents"});
        if (!Contents || !Contents->is_array()) {
            return;
        }
        const json* Button = nullptr;
        for (const auto& Wrapper : *Contents) {
            Button = Nav::Find(Wrapper, {"musicShelfRenderer", "subheaders", 0, "musicSideAlignedItemRenderer", "startItems", 0, "musicSortFilterButtonRenderer"});
            if (Button) {
                break;
            }
        }
        if (!Button) {
            return;
        }
        std::map<std::string, std::string> CodeByKey;
        if (const json* Mutations = Nav::Find(Response, {"frameworkUpdates", "entityBatchUpdate", "mutations"}); Mutations && Mutations->is_array()) {
            for (const auto& M : *Mutations) {
                const std::string Code = Nav::String(M, {"payload", "musicFormBooleanChoice", "opaqueToken"});
                if (M.is_object() && IsCountryCode(Code)) {
                    CodeByKey[Nav::String(M, {"entityKey"})] = Code;
                }
            }
        }
        const std::string Selected = Nav::Text(Nav::Find(*Button, {"title"}));
        if (const json* Options = Nav::Find(*Button, {"menu", "musicMultiSelectMenuRenderer", "options"}); Options && Options->is_array()) {
            for (const auto& Option : *Options) {
                const json* Item = Nav::Find(Option, {"musicMultiSelectMenuItemRenderer"});
                if (!Item) {
                    continue;
                }
                const std::string Name = Nav::Text(Nav::Find(*Item, {"title"}));
                const auto Code = CodeByKey.find(Nav::String(*Item, {"formItemEntityKey"}));
                if (Name.empty() || Code == CodeByKey.end()) {
                    continue;
                }
                if (Name == Selected) {
                    Page.Country = Code->second;
                }
                Page.Countries.emplace_back(Name, Code->second);
            }
        }
        if (Page.Countries.empty()) {
            Nav::ReportDrift("Charts.countryPicker");
        }
    }
} // namespace

Result<ShelfPage> ParseShelfPage(const json& Response) {
    const json* SectionList = Renderers::FindSectionList(Response);
    if (!SectionList) {
        Nav::ReportDrift("ShelfPage.sectionList");
        return MakeError(ErrorCode::ParseError, "page has no sectionListRenderer");
    }
    ShelfPage Page = Renderers::ParseSectionList(*SectionList);
    Page.Title = Nav::Text(Nav::Find(Response, {"header", "musicHeaderRenderer", "title"}));
    ParseCountryPicker(Response, *SectionList, Page);
    // Library tabs put a single grid/shelf inside an itemSectionRenderer.
    if (const json* Contents = Nav::Find(*SectionList, {"contents"}); Contents && Contents->is_array()) {
        for (const auto& Wrapper : *Contents) {
            if (const json* Inner = Nav::Find(Wrapper, {"itemSectionRenderer", "contents"}); Inner && Inner->is_array()) {
                for (const auto& InnerWrapper : *Inner) {
                    if (auto S = Renderers::ParseShelf(InnerWrapper)) {
                        Page.Shelves.push_back(std::move(*S));
                    }
                }
            }
        }
    }
    return Page;
}

Result<ShelfPage> ParseContinuation(const json& Response) {
    ShelfPage Page;
    if (const json* Cont = Nav::Find(Response, {"continuationContents"}); Cont && Cont->is_object() && !Cont->empty()) {
        {
            const std::string Kind = Cont->begin().key();
            const json& Body = Cont->begin().value();
            if (Kind == "sectionListContinuation") {
                Page = Renderers::ParseSectionList(Body);
            } else {
                // musicShelfContinuation / musicPlaylistShelfContinuation / gridContinuation share the item lists.
                json Wrapper = {{Kind == "gridContinuation" ? "gridRenderer" : "musicShelfRenderer", Body}};
                if (auto S = Renderers::ParseShelf(Wrapper)) {
                    Page.Shelves.push_back(std::move(*S));
                }
                Page.ContinuationToken = Renderers::ContinuationToken(Body);
            }
            return Page;
        }
    }
    if (const json* Actions = Nav::Find(Response, {"onResponseReceivedActions"}); Actions && Actions->is_array()) {
        for (const auto& Action : *Actions) {
            if (const json* Items = Nav::Find(Action, {"appendContinuationItemsAction", "continuationItems"})) {
                json Wrapper = {{"musicShelfRenderer", {{"contents", *Items}}}};
                if (auto S = Renderers::ParseShelf(Wrapper)) {
                    Page.ContinuationToken = S->ContinuationToken;
                    Page.Shelves.push_back(std::move(*S));
                }
                return Page;
            }
        }
    }
    Nav::ReportDrift("Continuation.shape");
    return MakeError(ErrorCode::ParseError, "unrecognised continuation response");
}

Result<Playlist> ParsePlaylist(const json& Response, const std::string& PlaylistId) {
    Playlist Out;
    Out.Id = PlaylistId.starts_with("VL") ? PlaylistId.substr(2) : PlaylistId;
    const json* Header = FindResponsiveHeader(Response, &Out.bOwned);
    const json* Shelf = FindSecondaryShelf(Response, "musicPlaylistShelfRenderer");
    if (!Shelf) {
        Shelf = FindSecondaryShelf(Response, "musicShelfRenderer");
    }
    if (!Shelf) {
        Nav::ReportDrift("Playlist.shelf");
        return MakeError(ErrorCode::ParseError, "playlist page has no track shelf");
    }
    if (Header) {
        Out.Title = Nav::Text(Nav::Find(*Header, {"title"}));
        Out.Author = Nav::Text(Nav::Find(*Header, {"straplineTextOne"}));
        Out.AuthorId = Nav::String(*Header, {"straplineTextOne", "runs", 0, "navigationEndpoint", "browseEndpoint", "browseId"});
        if (Out.Author.empty()) {
            // Editorial playlists name their curator in a facepile instead ("YouTube Music").
            Out.Author = Nav::String(*Header, {"facepile", "avatarStackViewModel", "text", "content"});
        }
        Out.Year = YearIn(Nav::Find(*Header, {"subtitle", "runs"}));
        const CountAndDuration Counts = ParseSecondSubtitle(Nav::Text(Nav::Find(*Header, {"secondSubtitle"})));
        Out.DurationLabel = Counts.Duration;
        Out.Description = Nav::Text(Nav::Find(*Header, {"description", "musicDescriptionShelfRenderer", "description"}));
        Out.ThumbnailUrl = Nav::BestThumbnail(Nav::Find(*Header, {"thumbnail"}));
        Out.TrackCount = Counts.Count;
        const std::string Sub = Nav::Text(Nav::Find(*Header, {"subtitle"}));
        Out.Privacy = Sub.find("Private") != std::string::npos ? "PRIVATE" : Sub.find("Unlisted") != std::string::npos ? "UNLISTED" : "PUBLIC";
    } else {
        Nav::ReportDrift("Playlist.header");
    }
    Out.Tracks = TracksFrom(Nav::Find(*Shelf, {"contents"}));
    Out.ContinuationToken = Renderers::ContinuationToken(*Shelf);
    if (Out.TrackCount == 0) {
        Out.TrackCount = static_cast<int>(Out.Tracks.size());
    }
    return Out;
}

Result<Album> ParseAlbum(const json& Response, const std::string& BrowseId) {
    Album Out;
    Out.BrowseId = BrowseId;
    const json* Header = FindResponsiveHeader(Response, nullptr);
    const json* Shelf = FindSecondaryShelf(Response, "musicShelfRenderer");
    if (!Header || !Shelf) {
        Nav::ReportDrift("Album.headerOrShelf");
        return MakeError(ErrorCode::ParseError, "album page shape not recognised");
    }
    Out.Title = Nav::Text(Nav::Find(*Header, {"title"}));
    const json* Subtitle = Nav::Find(*Header, {"subtitle", "runs"});
    if (Subtitle && Subtitle->is_array()) {
        // "Album • 2024" (type first, year last)
        if (!Subtitle->empty()) { Out.Type = (*Subtitle)[0].value("text", ""); }
        for (const auto& Run : *Subtitle) {
            const std::string Text = Run.value("text", "");
            if (Text.size() == 4 && Text.find_first_not_of("0123456789") == std::string::npos) { Out.Year = Text; }
        }
    }
    if (const json* Strap = Nav::Find(*Header, {"straplineTextOne", "runs"}); Strap && Strap->is_array()) {
        for (const auto& Run : *Strap) {
            const std::string Text = Run.value("text", "");
            if (Text.empty() || Text == " • " || Text == " & " || Text == ", ") { continue; }
            Out.Artists.push_back({Nav::String(Run, {"navigationEndpoint", "browseEndpoint", "browseId"}), Text});
        }
    }
    Out.ThumbnailUrl = Nav::BestThumbnail(Nav::Find(*Header, {"thumbnail"}));
    Out.Description = Nav::Text(Nav::Find(*Header, {"description", "musicDescriptionShelfRenderer", "description"}));
    const std::string Second = Nav::Text(Nav::Find(*Header, {"secondSubtitle"}));
    const CountAndDuration Counts = ParseSecondSubtitle(Second);
    Out.TrackCount = Counts.Count;
    Out.DurationLabel = Counts.Duration;
    Out.AudioPlaylistId = FindWatchPlaylistId(*Header);
    Out.bExplicit = Nav::Find(*Header, {"subtitleBadge"}) != nullptr;
    // "Save to library" is a toggle whose endpoints like/unlike the album's audio playlist.
    if (const json* Buttons = Nav::Find(*Header, {"buttons"}); Buttons && Buttons->is_array()) {
        for (const auto& Button : *Buttons) {
            const json* Toggle = Nav::Find(Button, {"toggleButtonRenderer"});
            if (Toggle && Nav::Find(*Toggle, {"defaultServiceEndpoint", "likeEndpoint"})) {
                Out.bInLibrary = Toggle->value("isToggled", false);
                break;
            }
        }
    }

    // Carousels after the track list ("Releases for you", other versions).
    if (const json* Secondary = Nav::Find(Response, {"contents", "twoColumnBrowseResultsRenderer", "secondaryContents", "sectionListRenderer"})) {
        ShelfPage Below = Renderers::ParseSectionList(*Secondary);
        for (auto& More : Below.Shelves) {
            if (!More.Cards.empty()) {
                Out.MoreShelves.push_back(std::move(More));
            }
        }
    }
    Out.Tracks = TracksFrom(Nav::Find(*Shelf, {"contents"}));
    for (Track& T : Out.Tracks) {
        // Album rows omit album, art and often artists: inherit from the header.
        if (T.Album.Name.empty()) { T.Album = {BrowseId, Out.Title}; }
        if (T.ThumbnailUrl.empty()) { T.ThumbnailUrl = Out.ThumbnailUrl; }
        if (T.Artists.empty()) { T.Artists = Out.Artists; }
    }
    if (Out.TrackCount == 0) {
        Out.TrackCount = static_cast<int>(Out.Tracks.size());
    }
    return Out;
}

Result<Artist> ParseArtist(const json& Response, const std::string& ChannelId) {
    Artist Out;
    Out.ChannelId = ChannelId;
    const json* Header = Nav::Find(Response, {"header", "musicImmersiveHeaderRenderer"});
    if (!Header) {
        Header = Nav::Find(Response, {"header", "musicVisualHeaderRenderer"});
    }
    if (!Header) {
        Nav::ReportDrift("Artist.header");
        return MakeError(ErrorCode::ParseError, "artist page has no header");
    }
    Out.Name = Nav::Text(Nav::Find(*Header, {"title"}));
    Out.Description = Nav::Text(Nav::Find(*Header, {"description"}));
    Out.ThumbnailUrl = Nav::BestThumbnail(Nav::Find(*Header, {"thumbnail"}));
    if (const json* Sub = Nav::Find(*Header, {"subscriptionButton", "subscribeButtonRenderer"})) {
        Out.bSubscribed = Sub->value("subscribed", false);
        Out.SubscriberCountText = Nav::Text(Nav::Find(*Sub, {"subscriberCountText"}));
        if (const std::string Id = Sub->value("channelId", ""); !Id.empty()) { Out.ChannelId = Id; }
        if (const json* Endpoints = Nav::Find(*Sub, {"serviceEndpoints"}); Endpoints && Endpoints->is_array()) {
            for (const auto& Endpoint : *Endpoints) {
                if (const std::string Params = Nav::String(Endpoint, {"subscribeEndpoint", "params"}); !Params.empty()) {
                    Out.SubscribeParams = Params;
                }
            }
        }
    }
    Out.MonthlyListenersText = Nav::Text(Nav::Find(*Header, {"monthlyListenerCount"}));
    Out.ShuffleId = Nav::String(*Header, {"playButton", "buttonRenderer", "navigationEndpoint", "watchEndpoint", "playlistId"});
    Out.RadioId = Nav::String(*Header, {"startRadioButton", "buttonRenderer", "navigationEndpoint", "watchEndpoint", "playlistId"});
    if (const json* SectionList = Renderers::FindSectionList(Response)) {
        Out.Shelves = Renderers::ParseSectionList(*SectionList).Shelves;
    }
    return Out;
}

Result<SearchResults> ParseSearch(const json& Response) {
    const json* SectionList = Renderers::FindSectionList(Response);
    if (!SectionList) {
        Nav::ReportDrift("Search.sectionList");
        return MakeError(ErrorCode::ParseError, "search response shape not recognised");
    }
    SearchResults Out;
    Out.Page = Renderers::ParseSectionList(*SectionList);
    // Unfiltered results (late 2026): no category shelves, but a flat run of itemSectionRenderers
    // with one mixed-type list row each. Group the rows by kind, in order of first appearance,
    // so the page still reads as "Songs", "Albums", "Artists", ...
    if (const json* Contents = Nav::Find(*SectionList, {"contents"}); Contents && Contents->is_array()) {
        std::vector<Shelf> Groups;
        const auto GroupFor = [&Groups](const char* Title) -> Shelf& {
            for (Shelf& S : Groups) {
                if (S.Title == Title) {
                    return S;
                }
            }
            return Groups.emplace_back(Shelf{.Title = Title});
        };
        for (const auto& Wrapper : *Contents) {
            const json* Items = Nav::Find(Wrapper, {"itemSectionRenderer", "contents"});
            if (!Items || !Items->is_array()) {
                continue;
            }
            for (const auto& Entry : *Items) {
                const json* Row = Nav::Find(Entry, {"musicResponsiveListItemRenderer"});
                if (!Row) {
                    continue;
                }
                if (auto T = Renderers::ParseListItemAsTrack(*Row)) {
                    // Rows are typed by their first plain run ("Song", "Video", "Episode").
                    const std::string Type = Nav::String(*Row, {"flexColumns", 1, "musicResponsiveListItemFlexColumnRenderer", "text", "runs", 0, "text"});
                    GroupFor(Type == "Video" ? "Videos" : Type == "Episode" ? "Episodes" : "Songs").Tracks.push_back(std::move(*T));
                } else if (auto C = Renderers::ParseListItemAsCard(*Row)) {
                    const char* Title = C->Kind == ItemKind::Album || C->Kind == ItemKind::Single ? "Albums"
                                      : C->Kind == ItemKind::Artist                               ? "Artists"
                                      : C->Kind == ItemKind::Playlist                             ? "Playlists"
                                      : C->Kind == ItemKind::Podcast                              ? "Podcasts"
                                                                                                  : "More results";
                    GroupFor(Title).Cards.push_back(std::move(*C));
                }
            }
        }
        for (Shelf& S : Groups) {
            Out.Page.Shelves.push_back(std::move(S));
        }
    }
    if (const json* Contents = Nav::Find(*SectionList, {"contents"}); Contents && Contents->is_array()) {
        for (const auto& Wrapper : *Contents) {
            const json* Top = Nav::Find(Wrapper, {"musicCardShelfRenderer"});
            if (!Top) {
                continue;
            }
            Card C;
            C.Title = Nav::Text(Nav::Find(*Top, {"title"}));
            const json* Endpoint = Nav::Find(*Top, {"title", "runs", 0, "navigationEndpoint"});
            C.Kind = Renderers::KindFromEndpoint(Endpoint);
            if (Endpoint) {
                C.BrowseId = Nav::String(*Endpoint, {"browseEndpoint", "browseId"});
                C.VideoId = Nav::String(*Endpoint, {"watchEndpoint", "videoId"});
            }
            C.Subtitle = Nav::Text(Nav::Find(*Top, {"subtitle"}));
            C.ThumbnailUrl = Nav::BestThumbnail(Nav::Find(*Top, {"thumbnail"}));
            if (!C.Title.empty()) {
                Out.TopResult = std::move(C);
            }
            break;
        }
    }
    return Out;
}

std::vector<std::string> ParseSearchSuggestions(const json& Response) {
    std::vector<std::string> Out;
    const json* Sections = Nav::Find(Response, {"contents"});
    if (!Sections || !Sections->is_array()) {
        return Out;
    }
    for (const auto& Section : *Sections) {
        const json* Items = Nav::Find(Section, {"searchSuggestionsSectionRenderer", "contents"});
        if (!Items || !Items->is_array()) {
            continue;
        }
        for (const auto& Item : *Items) {
            for (const char* Kind : {"historySuggestionRenderer", "searchSuggestionRenderer"}) {
                if (const json* S = Nav::Find(Item, {Kind, "suggestion"})) {
                    if (std::string Text = Nav::Text(S); !Text.empty()) {
                        Out.push_back(std::move(Text));
                    }
                }
            }
        }
    }
    return Out;
}

std::optional<Track> ParsePanelVideo(const json& R) {
    Track Out;
    Out.VideoId = R.value("videoId", "");
    if (Out.VideoId.empty()) {
        return std::nullopt;
    }
    Out.Title = Nav::Text(Nav::Find(R, {"title"}));
    Out.SetVideoId = R.value("playlistSetVideoId", "");
    Out.DurationLabel = Nav::Text(Nav::Find(R, {"lengthText"}));
    Out.DurationSeconds = Nav::ParseDuration(Out.DurationLabel);
    Out.ThumbnailUrl = Nav::BestThumbnail(Nav::Find(R, {"thumbnail"}));
    if (const json* Runs = Nav::Find(R, {"longBylineText", "runs"}); Runs && Runs->is_array()) {
        for (const auto& Run : *Runs) {
            const std::string Text = Run.value("text", "");
            const std::string Id = Nav::String(Run, {"navigationEndpoint", "browseEndpoint", "browseId"});
            if (Id.starts_with("UC")) { Out.Artists.push_back({Id, Text}); }
            else if (Id.starts_with("MPRE")) { Out.Album = {Id, Text}; }
        }
    }
    if (const json* Badges = Nav::Find(R, {"badges"}); Badges && Badges->is_array()) {
        for (const auto& B : *Badges) {
            if (Nav::String(B, {"musicInlineBadgeRenderer", "icon", "iconType"}) == "MUSIC_EXPLICIT_BADGE") { Out.bExplicit = true; }
        }
    }
    Out.bIsAvailable = !R.value("unplayableText", json::object()).contains("runs");
    return Out;
}

Result<WatchNext> ParseWatchNext(const json& Response) {
    const json* Tabs = Nav::Find(Response, {"contents", "singleColumnMusicWatchNextResultsRenderer", "tabbedRenderer", "watchNextTabbedResultsRenderer", "tabs"});
    if (!Tabs || !Tabs->is_array() || Tabs->empty()) {
        Nav::ReportDrift("WatchNext.tabs");
        return MakeError(ErrorCode::ParseError, "next response shape not recognised");
    }
    WatchNext Out;
    const json* Panel = Nav::Find((*Tabs)[0], {"tabRenderer", "content", "musicQueueRenderer", "content", "playlistPanelRenderer"});
    if (Panel) {
        Out.PlaylistId = Panel->value("playlistId", "");
        if (const json* Contents = Nav::Find(*Panel, {"contents"}); Contents && Contents->is_array()) {
            for (const auto& Item : *Contents) {
                if (const json* V = Nav::Find(Item, {"playlistPanelVideoRenderer"})) {
                    if (auto T = ParsePanelVideo(*V)) { Out.Queue.push_back(std::move(*T)); }
                } else if (const json* W = Nav::Find(Item, {"playlistPanelVideoWrapperRenderer"})) {
                    // Song with a music-video counterpart (ATV ↔ OMV).
                    const json* Primary = Nav::Find(*W, {"primaryRenderer", "playlistPanelVideoRenderer"});
                    const json* Counter = Nav::Find(*W, {"counterpart", 0, "counterpartRenderer", "playlistPanelVideoRenderer"});
                    if (Primary) {
                        if (auto T = ParsePanelVideo(*Primary)) {
                            if (Counter) { Out.Counterparts.emplace_back(T->VideoId, Counter->value("videoId", "")); }
                            Out.Queue.push_back(std::move(*T));
                        }
                    }
                }
            }
        }
        Out.ContinuationToken = Nav::String(*Panel, {"continuations", 0, "nextRadioContinuationData", "continuation"});
        if (Out.ContinuationToken.empty()) {
            Out.ContinuationToken = Renderers::ContinuationToken(*Panel);
        }
    }
    // The now-playing track's own rating sits in the player overlay, not in the queue rows.
    if (const json* Actions = Nav::Find(Response, {"playerOverlays", "playerOverlayRenderer", "actions"}); Actions && Actions->is_array()) {
        for (const auto& Action : *Actions) {
            const std::string Status = Nav::String(Action, {"likeButtonRenderer", "likeStatus"});
            if (!Status.empty()) {
                Out.CurrentLike = Status == "LIKE" ? LikeStatus::Like : Status == "DISLIKE" ? LikeStatus::Dislike : LikeStatus::Indifferent;
                break;
            }
        }
    }
    for (std::size_t Index = 1; Index < Tabs->size(); ++Index) {
        const std::string Id = Nav::String((*Tabs)[Index], {"tabRenderer", "endpoint", "browseEndpoint", "browseId"});
        if (Id.starts_with("MPLYt")) { Out.LyricsBrowseId = Id; }
        else if (Id.starts_with("MPTRt")) { Out.RelatedBrowseId = Id; }
    }
    return Out;
}

std::optional<PlainLyrics> ParseLyrics(const json& Response) {
    const json* Shelf = Nav::Find(Response, {"contents", "sectionListRenderer", "contents", 0, "musicDescriptionShelfRenderer"});
    if (!Shelf) {
        return std::nullopt; // no lyrics for this track (a normal case, not drift)
    }
    PlainLyrics Out;
    Out.Text = Nav::Text(Nav::Find(*Shelf, {"description"}));
    Out.Source = Nav::Text(Nav::Find(*Shelf, {"footer"}));
    if (Out.Text.empty()) {
        return std::nullopt;
    }
    return Out;
}

std::vector<Track> ParseQueue(const json& Response) {
    std::vector<Track> Out;
    const json* Datas = Nav::Find(Response, {"queueDatas"});
    if (!Datas || !Datas->is_array()) {
        return Out;
    }
    for (const auto& Data : *Datas) {
        const json* V = Nav::Find(Data, {"content", "playlistPanelVideoRenderer"});
        if (!V) {
            V = Nav::Find(Data, {"content", "playlistPanelVideoWrapperRenderer", "primaryRenderer", "playlistPanelVideoRenderer"});
        }
        if (V) {
            if (auto T = ParsePanelVideo(*V)) { Out.push_back(std::move(*T)); }
        }
    }
    return Out;
}

} // namespace unsignedhx::Pages
