#pragma once
#include <algorithm>
#include <atomic>
#include <format>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/Public/Migration/SpotifyClient.h"
#include "engine/Public/Migration/YtmTarget.h"
#include "engine/Public/Net/HttpClient.h"

/**
 * Test doubles for the migration feature: an in-memory YouTube Music account (FakeYtm) and an
 * in-memory Spotify Web API (FakeSpotify, served through SpotifyClient's SendFn or over a real
 * loopback socket). Nothing here talks to a real service or touches the real profile.
 */
namespace unsignedhx::MigrationTest {

    /** A 22-character Spotify id from a short name ("a" -> "a000000000000000000000"). */
    inline std::string Sid(const std::string& Name) {
        std::string Out = Name;
        Out.resize(22, '0');
        return Out;
    }

    /** An 11-character video id from a short name. */
    inline std::string Vid(const std::string& Name) {
        std::string Out = Name;
        Out.resize(11, '_');
        return Out;
    }

    /** A YouTube Music song. */
    inline Track Song(const std::string& VideoId, const std::string& Title, const std::string& Artist, const int Seconds = 200,
                      const std::string& Album = {}) {
        Track T;
        T.VideoId = VideoId;
        T.Title = Title;
        T.Artists = {{"UC" + Artist, Artist}};
        T.Album.Name = Album;
        T.DurationSeconds = Seconds;
        return T;
    }

    /** In-memory YouTube Music account: a search catalog, likes, playlists, albums, artists. */
    class FakeYtm final : public IYtmTarget {
    public:
        /** Everything search can find. */
        std::vector<Track> Catalog;
        std::set<std::string> Liked;
        std::vector<Playlist> Playlists;
        std::vector<Card> AlbumCards;
        std::map<std::string, Album> Albums;
        std::vector<Card> ArtistCards;
        std::map<std::string, Artist> Artists;
        std::set<std::string> SavedAlbums;
        std::set<std::string> Subscribed;
        std::string Account = "account";
        bool bSignedIn = true;
        /** Number of SearchSongs calls (each is one paced request). */
        std::atomic<int> Searches{0};
        std::atomic<int> Writes{0};
        /** Next N searches fail with this code. */
        int FailSearches = 0;
        ErrorCode FailCode = ErrorCode::RateLimited;
        std::mutex M;
        /** Called at the start of every SearchSongs, outside M (a test holds the worker busy with it). */
        std::function<void()> BeforeSearch;

        Result<std::vector<Track>> SearchSongs(const std::string& Query, const std::stop_token&) override {
            if (BeforeSearch) {
                BeforeSearch();
            }
            std::scoped_lock Lock(M);
            ++Searches;
            if (FailSearches > 0) {
                --FailSearches;
                return MakeError(FailCode, "fake failure");
            }
            std::vector<Track> Out;
            // A crude search engine: songs whose title starts with the query's first word.
            const std::string Q = Lower(Query);
            const std::string Word = Q.substr(0, Q.find(' '));
            for (const Track& T : Catalog) {
                const std::string Title = Lower(T.Title);
                if (!Word.empty() && Title.substr(0, Title.find(' ')) == Word) {
                    Out.push_back(T);
                }
            }
            return Out;
        }
        Result<std::vector<Card>> SearchAlbums(const std::string&, const std::stop_token&) override { return AlbumCards; }
        Result<std::vector<Card>> SearchArtists(const std::string&, const std::stop_token&) override { return ArtistCards; }
        Result<Album> GetAlbum(const std::string& BrowseId, const std::stop_token&) override {
            const auto It = Albums.find(BrowseId);
            if (It == Albums.end()) {
                return MakeError(ErrorCode::NotFound, "no album");
            }
            Album A = It->second;
            A.bInLibrary = SavedAlbums.contains(A.AudioPlaylistId);
            return A;
        }
        Result<Artist> GetArtist(const std::string& ChannelId, const std::stop_token&) override {
            const auto It = Artists.find(ChannelId);
            if (It == Artists.end()) {
                return MakeError(ErrorCode::NotFound, "no artist");
            }
            Artist A = It->second;
            A.bSubscribed = Subscribed.contains(A.ChannelId);
            return A;
        }
        Result<Playlist> GetPlaylist(const std::string& PlaylistId, const std::stop_token&) override {
            std::scoped_lock Lock(M);
            for (const Playlist& P : Playlists) {
                if (P.Id == PlaylistId) {
                    return P;
                }
            }
            return MakeError(ErrorCode::NotFound, "no playlist");
        }
        std::vector<Track> LikedSongs() override {
            std::scoped_lock Lock(M);
            std::vector<Track> Out;
            for (const std::string& Id : Liked) {
                Out.push_back(Find(Id));
            }
            return Out;
        }
        bool LikedSongsComplete() override { return bLikedComplete.load(); }
        /** False: the synced library read the liked songs only in part. */
        std::atomic<bool> bLikedComplete{true};
        std::vector<Playlist> OwnedPlaylists() override {
            std::scoped_lock Lock(M);
            return Playlists;
        }
        bool IsSignedIn() override { return bSignedIn; }
        Result<void> RefreshLibrary(const std::stop_token&) override {
            if (const ErrorCode Code = RefreshFails.load(); Code != ErrorCode::None) {
                return MakeError(Code, "fake refresh failure");
            }
            return {};
        }
        /** Not None: RefreshLibrary fails with this code (Cancelled = the worker was stopped mid-refresh). */
        std::atomic<ErrorCode> RefreshFails{ErrorCode::None};
        std::string AccountKey() override {
            std::scoped_lock Lock(M);
            return Account;
        }
        Result<void> SetLiked(const std::string& VideoId, const bool bLike, const std::stop_token&) override {
            std::scoped_lock Lock(M);
            ++Writes;
            if (bLike) {
                Liked.insert(VideoId);
            } else {
                Liked.erase(VideoId);
            }
            return {};
        }
        Result<std::string> CreatePlaylist(const std::string& Title, const std::string& Description, const std::vector<std::string>& VideoIds,
                                           const std::stop_token&) override {
            std::scoped_lock Lock(M);
            ++Writes;
            Playlist P;
            P.Id = std::format("PLfake{}", Playlists.size() + 1);
            P.Title = Title;
            P.Description = Description;
            P.bOwned = true;
            for (const std::string& Id : VideoIds) {
                AddEntry(P, Id);
            }
            Playlists.push_back(P);
            return P.Id;
        }
        Result<void> AddToPlaylist(const std::string& PlaylistId, const std::vector<std::string>& VideoIds, const std::stop_token&) override {
            std::scoped_lock Lock(M);
            ++Writes;
            for (Playlist& P : Playlists) {
                if (P.Id == PlaylistId) {
                    for (const std::string& Id : VideoIds) {
                        AddEntry(P, Id);
                    }
                    return {};
                }
            }
            return MakeError(ErrorCode::NotFound, "no playlist");
        }
        Result<void> RemoveFromPlaylist(const std::string& PlaylistId, const std::vector<Track>& Entries, const std::stop_token&) override {
            std::scoped_lock Lock(M);
            ++Writes;
            for (Playlist& P : Playlists) {
                if (P.Id == PlaylistId) {
                    for (const Track& E : Entries) {
                        std::erase_if(P.Tracks, [&](const Track& T) { return T.SetVideoId == E.SetVideoId; });
                    }
                    return {};
                }
            }
            return MakeError(ErrorCode::NotFound, "no playlist");
        }
        Result<void> SaveAlbum(const std::string& AudioPlaylistId, const std::string&, const std::stop_token&) override {
            ++Writes;
            SavedAlbums.insert(AudioPlaylistId);
            return {};
        }
        Result<void> Subscribe(const std::string& ChannelId, const std::string&, const std::stop_token&) override {
            ++Writes;
            Subscribed.insert(ChannelId);
            return {};
        }

        /** Video ids of a playlist, in order. */
        std::vector<std::string> IdsOf(const std::string& PlaylistId) {
            std::scoped_lock Lock(M);
            std::vector<std::string> Out;
            for (const Playlist& P : Playlists) {
                if (P.Id == PlaylistId) {
                    for (const Track& T : P.Tracks) {
                        Out.push_back(T.VideoId);
                    }
                }
            }
            return Out;
        }

    private:
        int NextSet = 0;
        static std::string Lower(std::string S) {
            std::ranges::transform(S, S.begin(), [](const unsigned char C) { return static_cast<char>(std::tolower(C)); });
            return S;
        }
        Track Find(const std::string& Id) const {
            for (const Track& T : Catalog) {
                if (T.VideoId == Id) {
                    return T;
                }
            }
            Track T;
            T.VideoId = Id;
            T.Title = Id;
            return T;
        }
        void AddEntry(Playlist& P, const std::string& Id) {
            Track T = Find(Id);
            T.SetVideoId = std::format("set{}", ++NextSet);
            P.Tracks.push_back(T);
        }
    };

    /** A Spotify track as the fake stores it. */
    struct SpTrack {
        std::string Id;
        std::string Name;
        std::string Artist;
        int DurationMs = 200'000;
        std::string Album;
    };

    /** A Spotify playlist as the fake stores it. */
    struct SpPlaylist {
        std::string Id;
        std::string Name;
        std::string Owner = "me";
        std::vector<std::string> Items;
        int Snapshot = 1;
    };

    /**
     * In-memory Spotify Web API and accounts service (the February 2026 development-mode shape):
     * token endpoint, /me, /me/tracks, /me/playlists, /playlists/{id}(/items), /me/albums,
     * /me/following, /search, PUT/DELETE /me/library. Paginates with absolute `next` links.
     */
    class FakeSpotify {
    public:
        std::string Base = "https://api.spotify.com/v1";
        std::string Accounts = "https://accounts.spotify.com";
        std::map<std::string, SpTrack> Tracks;
        /** Liked Songs, newest first. */
        std::vector<std::string> Liked;
        std::vector<SpPlaylist> Playlists;
        std::vector<std::pair<std::string, std::string>> Albums;  // name, artist
        std::vector<std::string> FollowedArtists;
        int PageSize = 50;
        /** The user /me reports (a different value = the user connected another Spotify account). */
        std::string UserId = "me";
        /** Page links point off the API host (the client must stop and report a partial read). */
        bool bOffHostNext = false;
        /** The next N API calls answer 429 with this Retry-After. */
        int RateLimitNext = 0;
        std::string RetryAfter = "1";
        bool bQuota = false;
        /** The next API call answers 401 (expired access token). */
        bool bExpireNext = false;
        std::string IssuedRefresh = "refresh-1";
        int TokenCalls = 0;
        int ApiCalls = 0;
        std::vector<std::string> Log;
        std::vector<std::string> TokenForms;
        std::mutex M;

        void AddTrack(const std::string& Id, const std::string& Name, const std::string& Artist, const int DurationMs = 200'000) {
            Tracks[Id] = {Id, Name, Artist, DurationMs, {}};
        }

        /** The transport SpotifyClient uses. */
        SpotifyClient::SendFn Sender() {
            return [this](const HttpRequest& R, const std::stop_token&) -> Result<HttpResponse> { return Handle(R); };
        }

        /** Answers one request. */
        Result<HttpResponse> Handle(const HttpRequest& R) {
            std::scoped_lock Lock(M);
            HttpResponse Out;
            Out.Status = 200;
            const std::string Url = R.Url;
            if (Url.starts_with(Accounts + "/api/token")) {
                ++TokenCalls;
                TokenForms.push_back(R.Body);
                nlohmann::json J = {{"access_token", std::format("access-{}", TokenCalls)}, {"token_type", "Bearer"}, {"expires_in", 3600}};
                if (R.Body.find("grant_type=authorization_code") != std::string::npos) {
                    J["refresh_token"] = IssuedRefresh;
                }
                Out.Body = J.dump();
                return Out;
            }
            if (!Url.starts_with(Base + "/")) {
                Out.Status = 404;
                return Out;
            }
            ++ApiCalls;
            const std::string Method = R.Method == HttpMethod::Get ? "GET" : R.Method == HttpMethod::Post ? "POST" : R.Method == HttpMethod::Put ? "PUT" : "DELETE";
            std::string Path = Url.substr(Base.size());
            Log.push_back(Method + " " + Path);
            const auto Auth = R.Headers.find("Authorization");
            if (Auth == R.Headers.end() || !Auth->second.starts_with("Bearer access-")) {
                Out.Status = 401;
                return Out;
            }
            if (bExpireNext) {
                bExpireNext = false;
                Out.Status = 401;
                return Out;
            }
            if (RateLimitNext > 0) {
                --RateLimitNext;
                Out.Status = 429;
                Out.Headers["retry-after"] = RetryAfter;
                Out.Body = bQuota ? R"({"error":{"status":429,"reason":"QUOTA_EXCEEDED"}})" : R"({"error":{"status":429}})";
                return Out;
            }
            std::string Query;
            if (const std::size_t Q = Path.find('?'); Q != std::string::npos) {
                Query = Path.substr(Q + 1);
                Path.resize(Q);
            }
            const int Offset = IntParam(Query, "offset");
            if (Method == "GET" && Path == "/me") {
                Out.Body = nlohmann::json{{"id", UserId}, {"display_name", "Test <b>User</b>"}}.dump();
            } else if (Method == "GET" && Path == "/me/tracks") {
                Out.Body = PageOf(Path, Liked, Offset, [this](const std::string& Id) { return nlohmann::json{{"added_at", "2026-01-01T00:00:00Z"}, {"track", TrackJson(Id)}}; }).dump();
            } else if (Method == "GET" && Path == "/me/playlists") {
                std::vector<std::string> Ids;
                for (const SpPlaylist& P : Playlists) {
                    Ids.push_back(P.Id);
                }
                Out.Body = PageOf(Path, Ids, Offset, [this](const std::string& Id) { return PlaylistJson(*FindPlaylist(Id)); }).dump();
            } else if (Path.starts_with("/playlists/")) {
                std::string Rest = Path.substr(11);
                const bool bItems = Rest.ends_with("/items");
                if (bItems) {
                    Rest.resize(Rest.size() - 6);
                }
                SpPlaylist* P = FindPlaylist(Rest);
                if (!P) {
                    Out.Status = 404;
                } else if (!bItems && Method == "GET") {
                    Out.Body = PlaylistJson(*P).dump();
                } else if (bItems && Method == "GET") {
                    if (P->Owner != "me") {
                        Out.Status = 403; // development mode: not owned
                    } else {
                        Out.Body = PageOf(Path, P->Items, Offset, [this](const std::string& Id) { return nlohmann::json{{"item", TrackJson(Id)}}; }).dump();
                    }
                } else if (bItems && Method == "POST") {
                    const nlohmann::json Body = nlohmann::json::parse(R.Body);
                    for (const auto& U : Body["uris"]) {
                        P->Items.push_back(U.get<std::string>().substr(14));
                    }
                    ++P->Snapshot;
                    Out.Status = 201;
                    Out.Body = R"({"snapshot_id":"x"})";
                } else if (bItems && Method == "DELETE") {
                    const nlohmann::json Body = nlohmann::json::parse(R.Body);
                    for (const auto& I : Body["items"]) {
                        const std::string Id = I["uri"].get<std::string>().substr(14);
                        std::erase(P->Items, Id);
                    }
                    ++P->Snapshot;
                    Out.Body = R"({"snapshot_id":"y"})";
                } else {
                    Out.Status = 405;
                }
            } else if (Method == "GET" && Path == "/me/albums") {
                std::vector<std::string> Idx;
                for (std::size_t I = 0; I < Albums.size(); ++I) {
                    Idx.push_back(std::to_string(I));
                }
                Out.Body = PageOf(Path, Idx, Offset, [this](const std::string& I) {
                    const auto& [Name, Artist] = Albums[std::stoul(I)];
                    return nlohmann::json{{"album", {{"id", Sid("al" + I)}, {"name", Name}, {"artists", {{{"name", Artist}}}}}}};
                }).dump();
            } else if (Method == "GET" && Path == "/me/following") {
                nlohmann::json Items = nlohmann::json::array();
                for (const std::string& A : FollowedArtists) {
                    Items.push_back({{"id", Sid("ar" + A.substr(0, 3))}, {"name", A}});
                }
                Out.Body = nlohmann::json{{"artists", {{"items", Items}, {"next", nullptr}, {"total", Items.size()}}}}.dump();
            } else if (Method == "GET" && Path == "/search") {
                nlohmann::json Items = nlohmann::json::array();
                const std::string Q = Decode(StrParam(Query, "q"));
                for (const auto& [Id, T] : Tracks) {
                    const std::string First = T.Name.substr(0, T.Name.find(' '));
                    if (Q.find(First) != std::string::npos && Items.size() < 10) {
                        Items.push_back(TrackJson(Id));
                    }
                }
                Out.Body = nlohmann::json{{"tracks", {{"items", Items}}}}.dump();
            } else if (Path == "/me/library" && (Method == "PUT" || Method == "DELETE")) {
                std::string Uris = Decode(StrParam(Query, "uris"));
                std::size_t Start = 0;
                while (Start < Uris.size()) {
                    std::size_t End = Uris.find(',', Start);
                    if (End == std::string::npos) {
                        End = Uris.size();
                    }
                    const std::string Id = Uris.substr(Start, End - Start).substr(14);
                    std::erase(Liked, Id);
                    if (Method == "PUT") {
                        Liked.insert(Liked.begin(), Id);
                    }
                    Start = End + 1;
                }
            } else {
                Out.Status = 404;
            }
            return Out;
        }

        SpPlaylist* FindPlaylist(const std::string& Id) {
            for (SpPlaylist& P : Playlists) {
                if (P.Id == Id) {
                    return &P;
                }
            }
            return nullptr;
        }

    private:
        nlohmann::json TrackJson(const std::string& Id) {
            const SpTrack& T = Tracks.at(Id);
            return {{"type", "track"},
                    {"id", T.Id},
                    {"name", T.Name},
                    {"duration_ms", T.DurationMs},
                    {"explicit", false},
                    {"is_local", false},
                    {"artists", {{{"name", T.Artist}}}},
                    {"album", {{"name", T.Album}}},
                    {"external_ids", {{"isrc", "USABC2600001"}}}};
        }
        nlohmann::json PlaylistJson(const SpPlaylist& P) {
            return {{"id", P.Id}, {"name", P.Name}, {"description", ""}, {"snapshot_id", std::format("snap{}", P.Snapshot)},
                    {"owner", {{"id", P.Owner}}}, {"collaborative", false}, {"items", {{"total", P.Items.size()}}}};
        }
        nlohmann::json PageOf(const std::string& Path, const std::vector<std::string>& Ids, const int Offset,
                              const std::function<nlohmann::json(const std::string&)>& Row) {
            nlohmann::json Items = nlohmann::json::array();
            for (int I = Offset; I < static_cast<int>(Ids.size()) && I < Offset + PageSize; ++I) {
                Items.push_back(Row(Ids[static_cast<std::size_t>(I)]));
            }
            nlohmann::json Next = nullptr;
            if (Offset + PageSize < static_cast<int>(Ids.size())) {
                Next = std::format("{}{}?offset={}&limit={}", bOffHostNext ? std::string("https://evil.example/v1") : Base, Path, Offset + PageSize, PageSize);
            }
            return {{"items", Items}, {"next", Next}, {"total", Ids.size()}, {"offset", Offset}};
        }
        static std::string StrParam(const std::string& Query, const std::string& Name) {
            const std::string Key = Name + "=";
            std::size_t At = 0;
            while ((At = Query.find(Key, At)) != std::string::npos) {
                if (At == 0 || Query[At - 1] == '&') {
                    const std::size_t End = Query.find('&', At);
                    return Query.substr(At + Key.size(), End == std::string::npos ? std::string::npos : End - At - Key.size());
                }
                At += Key.size();
            }
            return {};
        }
        static int IntParam(const std::string& Query, const std::string& Name) {
            const std::string V = StrParam(Query, Name);
            return V.empty() ? 0 : std::stoi(V);
        }
        static std::string Decode(const std::string& V) {
            std::string Out;
            for (std::size_t I = 0; I < V.size(); ++I) {
                if (V[I] == '%' && I + 2 < V.size()) {
                    Out.push_back(static_cast<char>(std::stoi(V.substr(I + 1, 2), nullptr, 16)));
                    I += 2;
                } else {
                    Out.push_back(V[I] == '+' ? ' ' : V[I]);
                }
            }
            return Out;
        }
    };
} // namespace unsignedhx::MigrationTest
