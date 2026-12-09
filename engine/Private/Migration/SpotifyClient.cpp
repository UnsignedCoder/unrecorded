#include "engine/Public/Migration/SpotifyClient.h"

#include <algorithm>
#include <charconv>
#include <condition_variable>
#include <format>

#include <nlohmann/json.hpp>

#include "engine/Public/Assistant/ApiKeyStore.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Migration/Pkce.h"

namespace unsignedhx {

namespace {
    constexpr int MaxLikedSongs = 20'000;
    constexpr int MaxPlaylists = 2'000;
    constexpr int MaxPlaylistItems = 20'000;
    constexpr int MaxAlbumsOrArtists = 5'000;

    std::string StrOf(const nlohmann::json& J, const char* Name, const std::size_t MaxBytes = 300) {
        if (!J.is_object()) {
            return {};
        }
        const auto It = J.find(Name);
        return (It != J.end() && It->is_string()) ? CleanText(It->get<std::string>(), MaxBytes) : std::string();
    }

    int IntOf(const nlohmann::json& J, const char* Name) {
        if (!J.is_object()) {
            return 0;
        }
        const auto It = J.find(Name);
        if (It == J.end() || !It->is_number_integer()) {
            return 0;
        }
        return static_cast<int>(std::clamp<std::int64_t>(It->get<std::int64_t>(), 0, 1'000'000'000));
    }

    const nlohmann::json& Member(const nlohmann::json& J, const char* Name) {
        static const nlohmann::json Null;
        if (!J.is_object()) {
            return Null;
        }
        const auto It = J.find(Name);
        return It == J.end() ? Null : *It;
    }

    std::vector<std::string> NamesOf(const nlohmann::json& Artists) {
        std::vector<std::string> Out;
        if (!Artists.is_array()) {
            return Out;
        }
        for (const nlohmann::json& A : Artists) {
            std::string Name = StrOf(A, "name");
            if (!Name.empty() && Out.size() < 16) {
                Out.push_back(std::move(Name));
            }
        }
        return Out;
    }

    ErrorCode MapStatus(const long Status) {
        switch (Status) {
            case 401: return ErrorCode::AuthExpired;
            case 403: return ErrorCode::Forbidden;
            case 404: return ErrorCode::NotFound;
            case 429: return ErrorCode::RateLimited;
            default: return ErrorCode::HttpError;
        }
    }

    /** Spotify URIs for track ids (ids validated; invalid ones dropped). */
    std::vector<std::string> TrackUris(const std::vector<std::string>& Ids) {
        std::vector<std::string> Out;
        for (const std::string& Id : Ids) {
            if (IsValidSpotifyId(Id)) {
                Out.push_back("spotify:track:" + Id);
            }
        }
        return Out;
    }
} // namespace

SpotifyClient::SpotifyClient(SendFn InSend, SpotifyEndpoints InEndpoints) : Send(std::move(InSend)), Endpoints(std::move(InEndpoints)) {}

bool SpotifyClient::IsValidClientId(const std::string& Id) {
    return Id.size() == 32 && std::ranges::all_of(Id, [](const char C) { return (C >= '0' && C <= '9') || (C >= 'a' && C <= 'f'); });
}

std::string SpotifyClient::BuildAuthorizeUrl(const std::string& InClientId, const std::string& RedirectUri, const std::string& Challenge,
                                             const std::string& State) const {
    return std::format("{}/authorize?client_id={}&response_type=code&redirect_uri={}&code_challenge_method=S256&code_challenge={}&state={}&scope={}",
                       Endpoints.AccountsBase, Pkce::FormEncode(InClientId), Pkce::FormEncode(RedirectUri), Pkce::FormEncode(Challenge), Pkce::FormEncode(State),
                       Pkce::FormEncode(Scopes));
}

void SpotifyClient::SetCredentials(const std::string& InClientId, const std::string& InRefreshToken) {
    std::scoped_lock Lock(TokenMutex);
    ClientId = InClientId;
    ApiKeyStore::WipeSecret(RefreshToken);
    ApiKeyStore::WipeSecret(AccessToken);
    RefreshToken = InRefreshToken;
    AccessExpiry = {};
}

void SpotifyClient::Clear() {
    std::scoped_lock Lock(TokenMutex);
    ApiKeyStore::WipeSecret(RefreshToken);
    ApiKeyStore::WipeSecret(AccessToken);
    AccessExpiry = {};
}

bool SpotifyClient::HasCredentials() const {
    std::scoped_lock Lock(TokenMutex);
    return !RefreshToken.empty();
}

void SpotifyClient::SetRefreshTokenCallback(std::function<void(const std::string&)> Callback) {
    std::scoped_lock Lock(TokenMutex);
    OnRefreshToken = std::move(Callback);
}

Result<void> SpotifyClient::TokenRequest(const std::string& Form, const std::stop_token& Token) {
    if (!Limiter.Acquire(Token)) {
        return MakeError(ErrorCode::Cancelled, "cancelled");
    }
    ++RequestCount;
    HttpRequest Request;
    Request.Method = HttpMethod::Post;
    Request.Url = Endpoints.AccountsBase + "/api/token";
    Request.Headers = {{"Content-Type", "application/x-www-form-urlencoded"}, {"Accept", "application/json"}};
    Request.Body = Form;
    // A POST, so the one retry only covers a connection that never opened (ADR-0236): an
    // authorization code is single-use, and a resent grant after Spotify answered would fail.
    Request.MaxRetries = 1;
    Request.MaxResponseBytes = 64 * 1024;
    Request.bFollowRedirects = false;
    Request.bAllowLoopbackHttp = Endpoints.bAllowLoopbackHttp;
    Result<HttpResponse> Response = Send(Request, Token);
    ApiKeyStore::WipeSecret(Request.Body);
    if (!Response) {
        return std::unexpected(Response.error());
    }
    if (Response->Status == 400 || Response->Status == 401) {
        // invalid_grant: the refresh token was revoked (app access removed in Spotify's settings) or expired.
        std::scoped_lock Lock(TokenMutex);
        ApiKeyStore::WipeSecret(AccessToken);
        return MakeError(ErrorCode::AuthExpired, "Spotify refused the sign-in; connect Spotify again", static_cast<int>(Response->Status));
    }
    if (Response->Status != 200) {
        return MakeError(MapStatus(Response->Status), "Spotify's sign-in service answered with an error", static_cast<int>(Response->Status));
    }
    Result<nlohmann::json> Json = ParseJson(Response->Body, JsonLimits{.MaxDepth = 8, .MaxBytes = 64 * 1024});
    ApiKeyStore::WipeSecret(Response->Body);
    if (!Json || !Json->is_object()) {
        return MakeError(ErrorCode::ParseError, "Spotify's sign-in answer was unreadable");
    }
    const nlohmann::json& Access = Member(*Json, "access_token");
    if (!Access.is_string() || Access.get_ref<const std::string&>().empty() || Access.get_ref<const std::string&>().size() > 4096) {
        return MakeError(ErrorCode::ParseError, "Spotify's sign-in answer had no access token");
    }
    int ExpiresIn = IntOf(*Json, "expires_in");
    if (ExpiresIn <= 0) {
        ExpiresIn = 3600;
    }
    std::string NewRefresh;
    if (const nlohmann::json& R = Member(*Json, "refresh_token"); R.is_string()) {
        NewRefresh = R.get<std::string>();
    }
    std::function<void(const std::string&)> Callback;
    {
        std::scoped_lock Lock(TokenMutex);
        ApiKeyStore::WipeSecret(AccessToken);
        AccessToken = Access.get<std::string>();
        AccessExpiry = std::chrono::steady_clock::now() + std::chrono::seconds{std::max(60, ExpiresIn - 60)};
        // A refresh may or may not rotate the refresh token; keep the old one when none comes back.
        if (!NewRefresh.empty() && NewRefresh.size() <= 512 && NewRefresh != RefreshToken) {
            ApiKeyStore::WipeSecret(RefreshToken);
            RefreshToken = NewRefresh;
            Callback = OnRefreshToken;
        }
    }
    if (Callback) {
        Callback(NewRefresh);
    }
    ApiKeyStore::WipeSecret(NewRefresh);
    // The parsed document held the tokens too.
    if (auto It = Json->find("access_token"); It != Json->end() && It->is_string()) {
        ApiKeyStore::WipeSecret(It->get_ref<std::string&>());
    }
    if (auto It = Json->find("refresh_token"); It != Json->end() && It->is_string()) {
        ApiKeyStore::WipeSecret(It->get_ref<std::string&>());
    }
    return {};
}

Result<void> SpotifyClient::ExchangeCode(const std::string& InClientId, const std::string& Code, const std::string& RedirectUri, const std::string& Verifier,
                                         const std::stop_token& Token) {
    if (!IsValidClientId(InClientId)) {
        return MakeError(ErrorCode::InvalidArgument, "the Spotify client id should be 32 hex characters");
    }
    if (!Pkce::IsValidVerifier(Verifier) || Code.empty()) {
        return MakeError(ErrorCode::InvalidArgument, "invalid sign-in state");
    }
    {
        std::scoped_lock Lock(TokenMutex);
        ClientId = InClientId;
    }
    std::string Form = std::format("grant_type=authorization_code&code={}&redirect_uri={}&client_id={}&code_verifier={}", Pkce::FormEncode(Code),
                                   Pkce::FormEncode(RedirectUri), Pkce::FormEncode(InClientId), Pkce::FormEncode(Verifier));
    Result<void> Done = TokenRequest(Form, Token);
    ApiKeyStore::WipeSecret(Form);
    return Done;
}

Result<void> SpotifyClient::RefreshAccess(const std::stop_token& Token) {
    std::string Form;
    {
        std::scoped_lock Lock(TokenMutex);
        if (RefreshToken.empty() || ClientId.empty()) {
            return MakeError(ErrorCode::NotSignedIn, "Spotify isn't connected");
        }
        Form = std::format("grant_type=refresh_token&refresh_token={}&client_id={}", Pkce::FormEncode(RefreshToken), Pkce::FormEncode(ClientId));
    }
    Result<void> Done = TokenRequest(Form, Token);
    ApiKeyStore::WipeSecret(Form);
    return Done;
}

Result<nlohmann::json> SpotifyClient::Call(const HttpMethod Method, const std::string& Url, const std::string& Body, const std::stop_token& Token) {
    const std::string Absolute = Url.starts_with("/") ? Endpoints.ApiBase + Url : Url;
    if (!Absolute.starts_with(Endpoints.ApiBase + "/")) {
        return MakeError(ErrorCode::InvalidArgument, "refusing a Spotify URL off the API host");
    }
    bool bRefreshed = false;
    int RateRetries = 0;
    while (true) {
        bool bNeedAccess = false;
        {
            std::scoped_lock Lock(TokenMutex);
            if (RefreshToken.empty() && AccessToken.empty()) {
                return MakeError(ErrorCode::NotSignedIn, "Spotify isn't connected");
            }
            bNeedAccess = AccessToken.empty() || std::chrono::steady_clock::now() >= AccessExpiry;
        }
        if (bNeedAccess) {
            if (Result<void> R = RefreshAccess(Token); !R) {
                return std::unexpected(R.error());
            }
        }
        if (!Limiter.Acquire(Token)) {
            return MakeError(ErrorCode::Cancelled, "cancelled");
        }
        ++RequestCount;
        HttpRequest Request;
        Request.Method = Method;
        Request.Url = Absolute;
        Request.Body = Body;
        Request.MaxRetries = 0; // 429 and 5xx are handled here, with Retry-After
        Request.MaxResponseBytes = 8 * 1024 * 1024;
        Request.bFollowRedirects = false;
        Request.bAllowLoopbackHttp = Endpoints.bAllowLoopbackHttp;
        Request.Headers["Accept"] = "application/json";
        if (!Body.empty()) {
            Request.Headers["Content-Type"] = "application/json";
        }
        {
            std::scoped_lock Lock(TokenMutex);
            Request.Headers["Authorization"] = "Bearer " + AccessToken;
        }
        Result<HttpResponse> Response = Send(Request, Token);
        ApiKeyStore::WipeSecret(Request.Headers["Authorization"]);
        if (!Response) {
            return std::unexpected(Response.error());
        }
        const long Status = Response->Status;
        if (Status == 401 && !bRefreshed) {
            bRefreshed = true;
            std::scoped_lock Lock(TokenMutex);
            ApiKeyStore::WipeSecret(AccessToken); // forces a refresh on the next loop
            continue;
        }
        // A 429 is refused before any work; a 502/503 may come after the server acted, so a POST
        // (adding playlist items) isn't sent again on it: the items would be added twice (ADR-0236).
        if (Status == 429 || ((Status == 502 || Status == 503) && Method != HttpMethod::Post)) {
            int Seconds = Status == 429 ? 5 : 2;
            if (const auto It = Response->Headers.find("retry-after"); It != Response->Headers.end()) {
                int Parsed = 0;
                if (std::from_chars(It->second.data(), It->second.data() + It->second.size(), Parsed).ec == std::errc{} && Parsed >= 0) {
                    Seconds = Parsed;
                }
            }
            const bool bQuota = Response->Body.find("QUOTA_EXCEEDED") != std::string::npos;
            if (bQuota || std::chrono::seconds{Seconds} > Endpoints.MaxRetryAfter || ++RateRetries > 3) {
                YTM_LOG(LogMigration, Warning, "Spotify: rate limited ({}), retry after {} s", bQuota ? "quota" : "rate", Seconds);
                return MakeError(ErrorCode::RateLimited,
                                 bQuota ? "Spotify's daily quota for this app is used up; it continues later"
                                        : std::format("Spotify asked to slow down; it continues in {} s", Seconds),
                                 static_cast<int>(Status));
            }
            YTM_LOG(LogMigration, Info, "Spotify: 429/5xx, waiting {} s (Retry-After)", Seconds);
            std::mutex SleepMutex;
            std::condition_variable_any Sleep;
            std::unique_lock Lock(SleepMutex);
            Sleep.wait_for(Lock, Token, std::chrono::seconds{std::max(1, Seconds)}, [] { return false; });
            if (Token.stop_requested()) {
                return MakeError(ErrorCode::Cancelled, "cancelled");
            }
            continue;
        }
        if (Status < 200 || Status >= 300) {
            // The body is never put into the message: it can echo request data.
            return MakeError(MapStatus(Status), std::format("Spotify answered HTTP {}", Status), static_cast<int>(Status));
        }
        if (Response->Body.empty()) {
            return nlohmann::json::object();
        }
        Result<nlohmann::json> Json = ParseJson(Response->Body, JsonLimits{.MaxDepth = 32, .MaxBytes = 8 * 1024 * 1024});
        if (!Json) {
            // Some write endpoints answer with a bare snapshot id string or nothing useful.
            return nlohmann::json::object();
        }
        return std::move(*Json);
    }
}

Result<void> SpotifyClient::Paginate(const std::string& Path, const int MaxItems, const std::function<int(const nlohmann::json&)>& Take, const std::stop_token& Token,
                                     const char* Envelope, bool* OutComplete) {
    std::string Url = Path;
    int Taken = 0;
    int Pages = 0;
    bool bComplete = true;
    while (!Url.empty()) {
        if (Taken >= MaxItems || ++Pages > 1000) {
            bComplete = false; // Spotify still offers more: what was read is only part of the list
            break;
        }
        Result<nlohmann::json> Page = Call(HttpMethod::Get, Url, {}, Token);
        if (!Page) {
            return std::unexpected(Page.error());
        }
        const nlohmann::json& Paging = Envelope ? Member(*Page, Envelope) : *Page;
        if (!Paging.is_object()) {
            return MakeError(ErrorCode::ParseError, "Spotify answered with an unexpected page");
        }
        Taken += Take(Paging);
        const nlohmann::json& Next = Member(Paging, "next");
        Url = Next.is_string() ? Next.get<std::string>() : std::string();
        if (!Url.empty() && !Url.starts_with(Endpoints.ApiBase + "/")) {
            YTM_LOG(LogMigration, Warning, "Spotify: a page link pointed off the API host and was not followed");
            bComplete = false;
            break;
        }
    }
    if (OutComplete) {
        *OutComplete = bComplete;
    }
    return {};
}

SourceTrack SpotifyClient::ParseTrack(const nlohmann::json& Object) {
    SourceTrack T;
    if (!Object.is_object()) {
        return T;
    }
    const nlohmann::json& Type = Member(Object, "type");
    if ((Type.is_string() && Type.get_ref<const std::string&>() != "track") || (Member(Object, "is_local").is_boolean() && Member(Object, "is_local").get<bool>())) {
        return T;
    }
    T.Id = StrOf(Object, "id", 64);
    if (!IsValidSpotifyId(T.Id)) {
        T.Id.clear();
    }
    T.Title = StrOf(Object, "name");
    T.Artists = NamesOf(Member(Object, "artists"));
    T.Album = StrOf(Member(Object, "album"), "name");
    T.DurationMs = std::min(IntOf(Object, "duration_ms"), 24 * 3600 * 1000);
    T.bExplicit = Member(Object, "explicit").is_boolean() && Member(Object, "explicit").get<bool>();
    T.Isrc = StrOf(Member(Object, "external_ids"), "isrc", 16);
    if (T.Id.empty() || T.Title.empty()) {
        return {};
    }
    return T;
}

std::vector<SourceTrack> SpotifyClient::ParseTrackPage(const nlohmann::json& Page, int& OutSkipped) {
    std::vector<SourceTrack> Out;
    const nlohmann::json& Items = Member(Page, "items");
    if (!Items.is_array()) {
        return Out;
    }
    for (const nlohmann::json& Item : Items) {
        // Saved tracks and pre-2026 playlist items use "track"; the February 2026 rename uses "item".
        const nlohmann::json& Object = Member(Item, "item").is_object() ? Member(Item, "item") : Member(Item, "track");
        SourceTrack T = ParseTrack(Object);
        if (T.Id.empty()) {
            ++OutSkipped;
            continue;
        }
        Out.push_back(std::move(T));
    }
    return Out;
}

Result<SpotifyProfile> SpotifyClient::GetMe(const std::stop_token& Token) {
    Result<nlohmann::json> Me = Call(HttpMethod::Get, "/me", {}, Token);
    if (!Me) {
        return std::unexpected(Me.error());
    }
    SpotifyProfile P;
    P.UserId = StrOf(*Me, "id", 128);
    P.DisplayName = StrOf(*Me, "display_name", 120);
    if (P.DisplayName.empty()) {
        P.DisplayName = "Spotify user";
    }
    return P;
}

Result<std::vector<SourceTrack>> SpotifyClient::GetSavedTracks(const std::stop_token& Token, const std::function<void(int, int)>& Progress, bool* OutComplete) {
    std::vector<SourceTrack> Out;
    int Skipped = 0;
    Result<void> Done = Paginate("/me/tracks?limit=50", MaxLikedSongs, [&](const nlohmann::json& Page) {
        std::vector<SourceTrack> Batch = ParseTrackPage(Page, Skipped);
        const int N = static_cast<int>(Batch.size());
        std::ranges::move(Batch, std::back_inserter(Out));
        if (Progress) {
            Progress(static_cast<int>(Out.size()), IntOf(Page, "total"));
        }
        return N;
    }, Token, nullptr, OutComplete);
    if (!Done) {
        return std::unexpected(Done.error());
    }
    return Out;
}

Result<SpotifyLikedHead> SpotifyClient::GetSavedTracksHead(const std::stop_token& Token) {
    Result<nlohmann::json> Page = Call(HttpMethod::Get, "/me/tracks?limit=50", {}, Token);
    if (!Page) {
        return std::unexpected(Page.error());
    }
    SpotifyLikedHead Head;
    Head.Total = IntOf(*Page, "total");
    int Skipped = 0;
    for (const SourceTrack& T : ParseTrackPage(*Page, Skipped)) {
        Head.NewestIds.push_back(T.Id);
    }
    return Head;
}

Result<std::vector<SourcePlaylist>> SpotifyClient::GetPlaylists(const std::string& SelfUserId, const std::stop_token& Token) {
    std::vector<SourcePlaylist> Out;
    Result<void> Done = Paginate("/me/playlists?limit=50", MaxPlaylists, [&](const nlohmann::json& Page) {
        int N = 0;
        const nlohmann::json& Items = Member(Page, "items");
        if (!Items.is_array()) {
            return 0;
        }
        for (const nlohmann::json& P : Items) {
            SourcePlaylist Pl;
            Pl.Id = StrOf(P, "id", 64);
            if (!IsValidSpotifyId(Pl.Id)) {
                continue;
            }
            Pl.Name = StrOf(P, "name", 200);
            Pl.Description = StrOf(P, "description", 300);
            Pl.SnapshotId = StrOf(P, "snapshot_id", 128);
            const std::string Owner = StrOf(Member(P, "owner"), "id", 128);
            const bool bCollaborative = Member(P, "collaborative").is_boolean() && Member(P, "collaborative").get<bool>();
            Pl.bOwned = bCollaborative || (!SelfUserId.empty() && Owner == SelfUserId);
            const nlohmann::json& Counts = Member(P, "items").is_object() ? Member(P, "items") : Member(P, "tracks");
            Pl.TotalItems = IntOf(Counts, "total");
            Out.push_back(std::move(Pl));
            ++N;
        }
        return N;
    }, Token);
    if (!Done) {
        return std::unexpected(Done.error());
    }
    // Owned first (those are the ones whose items a development-mode app can read).
    std::ranges::stable_partition(Out, [](const SourcePlaylist& P) { return P.bOwned; });
    return Out;
}

Result<SourcePlaylist> SpotifyClient::GetPlaylistHeader(const std::string& PlaylistId, const std::string& SelfUserId, const std::stop_token& Token) {
    if (!IsValidSpotifyId(PlaylistId)) {
        return MakeError(ErrorCode::InvalidArgument, "invalid Spotify playlist id");
    }
    Result<nlohmann::json> P = Call(HttpMethod::Get, "/playlists/" + PlaylistId + "?fields=id,name,snapshot_id,owner(id),collaborative,items(total),tracks(total)", {}, Token);
    if (!P) {
        return std::unexpected(P.error());
    }
    SourcePlaylist Pl;
    Pl.Id = PlaylistId;
    Pl.Name = StrOf(*P, "name", 200);
    Pl.SnapshotId = StrOf(*P, "snapshot_id", 128);
    const bool bCollaborative = Member(*P, "collaborative").is_boolean() && Member(*P, "collaborative").get<bool>();
    Pl.bOwned = bCollaborative || StrOf(Member(*P, "owner"), "id", 128) == SelfUserId;
    const nlohmann::json& Counts = Member(*P, "items").is_object() ? Member(*P, "items") : Member(*P, "tracks");
    Pl.TotalItems = IntOf(Counts, "total");
    return Pl;
}

Result<void> SpotifyClient::GetPlaylistItems(SourcePlaylist& Playlist, const std::stop_token& Token) {
    if (!IsValidSpotifyId(Playlist.Id)) {
        return MakeError(ErrorCode::InvalidArgument, "invalid Spotify playlist id");
    }
    Playlist.Tracks.clear();
    Playlist.bItemsComplete = true;
    int Skipped = 0;
    Result<void> Done = Paginate("/playlists/" + Playlist.Id + "/items?limit=50", MaxPlaylistItems, [&](const nlohmann::json& Page) {
        std::vector<SourceTrack> Batch = ParseTrackPage(Page, Skipped);
        const int N = static_cast<int>(Batch.size());
        std::ranges::move(Batch, std::back_inserter(Playlist.Tracks));
        return N;
    }, Token, nullptr, &Playlist.bItemsComplete);
    if (!Done) {
        if (Done.error().Code == ErrorCode::Forbidden || Done.error().Code == ErrorCode::NotFound) {
            // Development mode: items of playlists the user doesn't own or collaborate on are withheld.
            Playlist.bItemsReadable = false;
            return {};
        }
        return Done;
    }
    Playlist.bItemsReadable = true;
    return {};
}

Result<std::vector<SourceAlbum>> SpotifyClient::GetSavedAlbums(const std::stop_token& Token) {
    std::vector<SourceAlbum> Out;
    Result<void> Done = Paginate("/me/albums?limit=50", MaxAlbumsOrArtists, [&](const nlohmann::json& Page) {
        int N = 0;
        const nlohmann::json& Items = Member(Page, "items");
        if (!Items.is_array()) {
            return 0;
        }
        for (const nlohmann::json& Item : Items) {
            const nlohmann::json& A = Member(Item, "album");
            SourceAlbum Album{StrOf(A, "id", 64), StrOf(A, "name"), NamesOf(Member(A, "artists"))};
            if (!Album.Title.empty()) {
                Out.push_back(std::move(Album));
                ++N;
            }
        }
        return N;
    }, Token);
    if (!Done) {
        return std::unexpected(Done.error());
    }
    return Out;
}

Result<std::vector<SourceArtist>> SpotifyClient::GetFollowedArtists(const std::stop_token& Token) {
    std::vector<SourceArtist> Out;
    Result<void> Done = Paginate("/me/following?type=artist&limit=50", MaxAlbumsOrArtists, [&](const nlohmann::json& Page) {
        int N = 0;
        const nlohmann::json& Items = Member(Page, "items");
        if (!Items.is_array()) {
            return 0;
        }
        for (const nlohmann::json& A : Items) {
            SourceArtist Artist{StrOf(A, "id", 64), StrOf(A, "name")};
            if (!Artist.Name.empty()) {
                Out.push_back(std::move(Artist));
                ++N;
            }
        }
        return N;
    }, Token, "artists");
    if (!Done) {
        return std::unexpected(Done.error());
    }
    return Out;
}

Result<std::vector<SourceTrack>> SpotifyClient::SearchTracks(const std::string& Query, const std::stop_token& Token) {
    const std::string Clean = CleanText(Query, 200);
    if (Clean.empty()) {
        return std::vector<SourceTrack>{};
    }
    Result<nlohmann::json> Page = Call(HttpMethod::Get, "/search?type=track&limit=10&q=" + Pkce::FormEncode(Clean), {}, Token);
    if (!Page) {
        return std::unexpected(Page.error());
    }
    std::vector<SourceTrack> Out;
    const nlohmann::json& Items = Member(Member(*Page, "tracks"), "items");
    if (Items.is_array()) {
        for (const nlohmann::json& Item : Items) {
            SourceTrack T = ParseTrack(Item);
            if (!T.Id.empty()) {
                Out.push_back(std::move(T));
            }
        }
    }
    return Out;
}

Result<void> SpotifyClient::SaveTracks(const std::vector<std::string>& TrackIds, const std::stop_token& Token) {
    const std::vector<std::string> Uris = TrackUris(TrackIds);
    for (std::size_t I = 0; I < Uris.size(); I += 40) {
        std::string List;
        for (std::size_t J = I; J < std::min(Uris.size(), I + 40); ++J) {
            List += (List.empty() ? "" : ",") + Uris[J];
        }
        if (Result<nlohmann::json> R = Call(HttpMethod::Put, "/me/library?uris=" + Pkce::FormEncode(List), {}, Token); !R) {
            return std::unexpected(R.error());
        }
    }
    return {};
}

Result<void> SpotifyClient::RemoveSavedTracks(const std::vector<std::string>& TrackIds, const std::stop_token& Token) {
    const std::vector<std::string> Uris = TrackUris(TrackIds);
    for (std::size_t I = 0; I < Uris.size(); I += 40) {
        std::string List;
        for (std::size_t J = I; J < std::min(Uris.size(), I + 40); ++J) {
            List += (List.empty() ? "" : ",") + Uris[J];
        }
        if (Result<nlohmann::json> R = Call(HttpMethod::Delete, "/me/library?uris=" + Pkce::FormEncode(List), {}, Token); !R) {
            return std::unexpected(R.error());
        }
    }
    return {};
}

Result<void> SpotifyClient::AddToPlaylist(const std::string& PlaylistId, const std::vector<std::string>& TrackIds, const std::stop_token& Token) {
    if (!IsValidSpotifyId(PlaylistId)) {
        return MakeError(ErrorCode::InvalidArgument, "invalid Spotify playlist id");
    }
    const std::vector<std::string> Uris = TrackUris(TrackIds);
    for (std::size_t I = 0; I < Uris.size(); I += 100) {
        const nlohmann::json Body = {{"uris", std::vector<std::string>(Uris.begin() + static_cast<std::ptrdiff_t>(I),
                                                                       Uris.begin() + static_cast<std::ptrdiff_t>(std::min(Uris.size(), I + 100)))}};
        if (Result<nlohmann::json> R = Call(HttpMethod::Post, "/playlists/" + PlaylistId + "/items", Body.dump(), Token); !R) {
            return std::unexpected(R.error());
        }
    }
    return {};
}

Result<void> SpotifyClient::RemoveFromPlaylist(const std::string& PlaylistId, const std::vector<std::string>& TrackIds, const std::stop_token& Token) {
    if (!IsValidSpotifyId(PlaylistId)) {
        return MakeError(ErrorCode::InvalidArgument, "invalid Spotify playlist id");
    }
    const std::vector<std::string> Uris = TrackUris(TrackIds);
    for (std::size_t I = 0; I < Uris.size(); I += 100) {
        nlohmann::json Items = nlohmann::json::array();
        for (std::size_t J = I; J < std::min(Uris.size(), I + 100); ++J) {
            Items.push_back({{"uri", Uris[J]}});
        }
        const nlohmann::json Body = {{"items", std::move(Items)}};
        if (Result<nlohmann::json> R = Call(HttpMethod::Delete, "/playlists/" + PlaylistId + "/items", Body.dump(), Token); !R) {
            return std::unexpected(R.error());
        }
    }
    return {};
}

} // namespace unsignedhx
