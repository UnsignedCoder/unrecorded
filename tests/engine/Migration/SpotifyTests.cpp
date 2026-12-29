// Spotify Web API client (against FakeSpotify, in process and over a real loopback socket through
// HttpClient) and the "Download your data" export importer (ADR-0191, ADR-0192).
#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <thread>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <nlohmann/json.hpp>

#include "engine/Public/Migration/SpotifyClient.h"
#include "engine/Public/Migration/SpotifyExport.h"
#include "engine/Public/Net/HttpClient.h"
#include "tests/engine/Migration/MigrationFakes.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;
using namespace unsignedhx::MigrationTest;

namespace {
    const std::string ClientId = "0123456789abcdef0123456789abcdef";

    /** A signed-in client on a fake with N liked songs. */
    struct Fixture {
        FakeSpotify Fake;
        SpotifyClient Client{Fake.Sender()};
        explicit Fixture(const int Liked = 0) {
            for (int I = 0; I < Liked; ++I) {
                const std::string Id = Sid(std::format("t{}x", I));
                Fake.AddTrack(Id, std::format("Song{} Title", I), "Artist");
                Fake.Liked.push_back(Id);
            }
            Client.SetCredentials(ClientId, "refresh-0");
        }
    };

    std::filesystem::path TempDir(const std::string& Name) {
        const std::filesystem::path Dir = Testing::TestTempDir("ytm-tests-migration") / Name;
        std::error_code Ec;
        std::filesystem::remove_all(Dir, Ec);
        std::filesystem::create_directories(Dir);
        return Dir;
    }

    void WriteText(const std::filesystem::path& File, const std::string& Text) {
        std::ofstream Out(File, std::ios::binary);
        Out << Text;
    }
} // namespace

TEST(SpotifyClient, AuthorizeUrlCarriesPkceStateAndScopes) {
    SpotifyClient C([](const HttpRequest&, const std::stop_token&) -> Result<HttpResponse> { return HttpResponse{}; });
    const std::string Url = C.BuildAuthorizeUrl(ClientId, "http://127.0.0.1:43821/callback", "challenge", "state123");
    EXPECT_TRUE(Url.starts_with("https://accounts.spotify.com/authorize?client_id=" + ClientId));
    EXPECT_NE(Url.find("response_type=code"), std::string::npos);
    EXPECT_NE(Url.find("code_challenge_method=S256&code_challenge=challenge"), std::string::npos);
    EXPECT_NE(Url.find("redirect_uri=http%3A%2F%2F127.0.0.1%3A43821%2Fcallback"), std::string::npos);
    EXPECT_NE(Url.find("state=state123"), std::string::npos);
    EXPECT_NE(Url.find("user-library-modify"), std::string::npos);
    EXPECT_TRUE(SpotifyClient::IsValidClientId(ClientId));
    EXPECT_FALSE(SpotifyClient::IsValidClientId("0123456789ABCDEF0123456789ABCDEF"));
    EXPECT_FALSE(SpotifyClient::IsValidClientId("short"));
}

TEST(SpotifyClient, ExchangeCodeSendsTheVerifierAndHandsOverTheRefreshToken) {
    FakeSpotify Fake;
    SpotifyClient C(Fake.Sender());
    std::string Stored;
    C.SetRefreshTokenCallback([&](const std::string& R) { Stored = R; });
    const std::string Verifier(64, 'v');
    ASSERT_TRUE(C.ExchangeCode(ClientId, "the-code", "http://127.0.0.1:1/callback", Verifier, {}));
    EXPECT_EQ(Stored, "refresh-1");
    EXPECT_TRUE(C.HasCredentials());
    ASSERT_EQ(Fake.TokenForms.size(), 1u);
    EXPECT_NE(Fake.TokenForms[0].find("code_verifier=" + Verifier), std::string::npos);
    EXPECT_NE(Fake.TokenForms[0].find("grant_type=authorization_code"), std::string::npos);
    EXPECT_EQ(Fake.TokenForms[0].find("client_secret"), std::string::npos) << "PKCE: no client secret on a desktop";
    EXPECT_FALSE(C.ExchangeCode(ClientId, "c", "r", "short-verifier", {}));
}

TEST(SpotifyClient, PaginatesLikedSongsAndRefreshesOn401) {
    Fixture F(120);
    F.Fake.bExpireNext = true;
    int LastRead = 0;
    Result<std::vector<SourceTrack>> All = F.Client.GetSavedTracks({}, [&](const int Read, const int) { LastRead = Read; });
    ASSERT_TRUE(All) << All.error().ToString();
    EXPECT_EQ(All->size(), 120u);
    EXPECT_EQ(LastRead, 120);
    EXPECT_EQ((*All)[0].Isrc, "USABC2600001");
    EXPECT_EQ(F.Fake.TokenCalls, 2) << "one refresh at start, one after the 401";
}

TEST(SpotifyClient, NeverFollowsANextLinkOffTheApiHost) {
    FakeSpotify Fake;
    SpotifyClient C([&](const HttpRequest& R, const std::stop_token& T) -> Result<HttpResponse> {
        Result<HttpResponse> Out = Fake.Handle(R);
        if (Out && R.Url.find("/me/tracks") != std::string::npos) {
            nlohmann::json J = nlohmann::json::parse(Out->Body);
            J["next"] = "https://evil.example/v1/me/tracks?offset=50";
            Out->Body = J.dump();
        }
        (void)T;
        return Out;
    });
    Fake.AddTrack(Sid("a"), "A", "X");
    Fake.Liked = {Sid("a")};
    C.SetCredentials(ClientId, "r");
    Result<std::vector<SourceTrack>> All = C.GetSavedTracks({});
    ASSERT_TRUE(All);
    EXPECT_EQ(All->size(), 1u);
    for (const std::string& Line : Fake.Log) {
        EXPECT_EQ(Line.find("evil"), std::string::npos);
    }
}

// Own-code exploit review 2026-11-28: a read that stops early must say so, or the sync takes the
// unread songs for removals (the classic two-way-sync mass deletion).
TEST(SpotifyClient, AReadThatStopsEarlyIsReportedIncomplete) {
    Fixture Whole(120);
    bool bComplete = false;
    ASSERT_TRUE(Whole.Client.GetSavedTracks({}, {}, &bComplete));
    EXPECT_TRUE(bComplete);

    Fixture OffHost(120);
    OffHost.Fake.bOffHostNext = true;
    bComplete = true;
    Result<std::vector<SourceTrack>> Part = OffHost.Client.GetSavedTracks({}, {}, &bComplete);
    ASSERT_TRUE(Part);
    EXPECT_EQ(Part->size(), 50u);
    EXPECT_FALSE(bComplete) << "an off-host next link ends the read, and the read is partial";

    Fixture Playlist(0);
    Playlist.Fake.bOffHostNext = true;
    SpPlaylist P{Sid("pl"), "Mine"};
    for (int I = 0; I < 70; ++I) {
        const std::string Id = Sid(std::format("p{}x", I));
        Playlist.Fake.AddTrack(Id, std::format("Song{} Title", I), "Artist");
        P.Items.push_back(Id);
    }
    Playlist.Fake.Playlists.push_back(P);
    SourcePlaylist Header;
    Header.Id = Sid("pl");
    ASSERT_TRUE(Playlist.Client.GetPlaylistItems(Header, {}));
    EXPECT_EQ(Header.Tracks.size(), 50u);
    EXPECT_FALSE(Header.bItemsComplete);
}

TEST(SpotifyClient, Honours429RetryAfterAndReportsQuota) {
    Fixture F(3);
    F.Fake.RateLimitNext = 1;
    F.Fake.RetryAfter = "1";
    const auto Start = std::chrono::steady_clock::now();
    ASSERT_TRUE(F.Client.GetSavedTracks({}));
    EXPECT_GE(std::chrono::steady_clock::now() - Start, std::chrono::milliseconds{900});

    F.Fake.RateLimitNext = 1;
    F.Fake.RetryAfter = "3600"; // longer than MaxRetryAfter: give up, don't hang
    Result<std::vector<SourceTrack>> Long = F.Client.GetSavedTracks({});
    ASSERT_FALSE(Long);
    EXPECT_EQ(Long.error().Code, ErrorCode::RateLimited);

    F.Fake.RateLimitNext = 1;
    F.Fake.RetryAfter = "1";
    F.Fake.bQuota = true;
    EXPECT_EQ(F.Client.GetSavedTracks({}).error().Code, ErrorCode::RateLimited);
}

TEST(SpotifyClient, ReadsPlaylistsAndOwnedItemsOnly) {
    Fixture F;
    F.Fake.AddTrack(Sid("a"), "Alpha", "X");
    F.Fake.AddTrack(Sid("b"), "Beta", "Y");
    F.Fake.Playlists = {{Sid("pf"), "Followed", "someone-else", {Sid("a")}}, {Sid("po"), "Mine", "me", {Sid("a"), Sid("b")}}};
    Result<std::vector<SourcePlaylist>> Lists = F.Client.GetPlaylists("me", {});
    ASSERT_TRUE(Lists);
    ASSERT_EQ(Lists->size(), 2u);
    EXPECT_EQ((*Lists)[0].Name, "Mine") << "owned first";
    EXPECT_TRUE((*Lists)[0].bOwned);
    EXPECT_FALSE((*Lists)[1].bOwned);
    ASSERT_TRUE(F.Client.GetPlaylistItems((*Lists)[0], {}));
    EXPECT_EQ((*Lists)[0].Tracks.size(), 2u) << "the 2026 `item` key is read";
    ASSERT_TRUE(F.Client.GetPlaylistItems((*Lists)[1], {}));
    EXPECT_FALSE((*Lists)[1].bItemsReadable) << "403 on a followed playlist is not an error";
}

TEST(SpotifyClient, WritesUseTheFebruary2026Endpoints) {
    Fixture F;
    F.Fake.AddTrack(Sid("a"), "Alpha", "X");
    F.Fake.Playlists = {{Sid("po"), "Mine", "me", {}}};
    std::vector<std::string> Many;
    for (int I = 0; I < 45; ++I) {
        Many.push_back(Sid(std::format("m{}x", I)));
    }
    ASSERT_TRUE(F.Client.SaveTracks(Many, {}));
    EXPECT_EQ(F.Fake.Liked.size(), 45u);
    int LibraryCalls = 0;
    for (const std::string& L : F.Fake.Log) {
        LibraryCalls += L.starts_with("PUT /me/library?uris=") ? 1 : 0;
    }
    EXPECT_EQ(LibraryCalls, 2) << "batches of 40";
    ASSERT_TRUE(F.Client.RemoveSavedTracks({Many[0], "not-an-id"}, {}));
    EXPECT_EQ(F.Fake.Liked.size(), 44u);
    ASSERT_TRUE(F.Client.AddToPlaylist(Sid("po"), {Sid("a")}, {}));
    EXPECT_EQ(F.Fake.FindPlaylist(Sid("po"))->Items.size(), 1u);
    ASSERT_TRUE(F.Client.RemoveFromPlaylist(Sid("po"), {Sid("a")}, {}));
    EXPECT_TRUE(F.Fake.FindPlaylist(Sid("po"))->Items.empty());
    EXPECT_FALSE(F.Client.AddToPlaylist("../me", {Sid("a")}, {}));
}

TEST(SpotifyClient, ParseTrackSkipsEpisodesLocalFilesAndJunk) {
    const nlohmann::json Page = nlohmann::json::parse(R"({"items":[
        {"track":{"type":"episode","id":"e000000000000000000000","name":"Podcast"}},
        {"track":{"type":"track","is_local":true,"id":null,"name":"Local"}},
        {"track":"garbage"},
        {"item":{"type":"track","id":"a000000000000000000000","name":"Real <script>","artists":[{"name":"X"}],"duration_ms":-5}}
    ]})");
    int Skipped = 0;
    const std::vector<SourceTrack> Out = SpotifyClient::ParseTrackPage(Page, Skipped);
    ASSERT_EQ(Out.size(), 1u);
    EXPECT_EQ(Skipped, 3);
    EXPECT_EQ(Out[0].Title, "Real <script>") << "kept as plain text; the UI never renders it as markup";
    EXPECT_EQ(Out[0].DurationMs, 0);
}

namespace {
    /** Serves FakeSpotify over a real HTTP/1.1 socket on 127.0.0.1 (one request per connection). */
    class LoopbackSpotifyServer {
    public:
        explicit LoopbackSpotifyServer(FakeSpotify& InFake) : Fake(InFake) {
            WSADATA Data{};
            WSAStartup(MAKEWORD(2, 2), &Data);
            Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            sockaddr_in Addr{};
            Addr.sin_family = AF_INET;
            Addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            bind(Listener, reinterpret_cast<sockaddr*>(&Addr), sizeof(Addr));
            listen(Listener, 8);
            int Len = sizeof(Addr);
            getsockname(Listener, reinterpret_cast<sockaddr*>(&Addr), &Len);
            Port = ntohs(Addr.sin_port);
            Fake.Base = std::format("http://127.0.0.1:{}/v1", Port);
            Fake.Accounts = std::format("http://127.0.0.1:{}", Port);
            Thread = std::thread([this] { Serve(); });
        }
        ~LoopbackSpotifyServer() {
            bStop = true;
            closesocket(Listener);
            Thread.join();
            WSACleanup();
        }
        std::uint16_t Port = 0;
        std::vector<std::string> Methods;

    private:
        void Serve() {
            while (!bStop) {
                const SOCKET C = accept(Listener, nullptr, nullptr);
                if (C == INVALID_SOCKET) {
                    return;
                }
                std::string Data;
                char Buffer[8192];
                std::size_t HeadEnd = std::string::npos;
                std::size_t Length = 0;
                while (true) {
                    const int N = recv(C, Buffer, sizeof(Buffer), 0);
                    if (N <= 0) {
                        break;
                    }
                    Data.append(Buffer, static_cast<std::size_t>(N));
                    if (HeadEnd == std::string::npos && (HeadEnd = Data.find("\r\n\r\n")) != std::string::npos) {
                        std::string Lower = Data.substr(0, HeadEnd);
                        std::ranges::transform(Lower, Lower.begin(), [](const unsigned char Ch) { return static_cast<char>(std::tolower(Ch)); });
                        if (const std::size_t At = Lower.find("content-length:"); At != std::string::npos) {
                            Length = std::stoul(Lower.substr(At + 15));
                        }
                    }
                    if (HeadEnd != std::string::npos && Data.size() >= HeadEnd + 4 + Length) {
                        break;
                    }
                }
                HttpRequest R;
                const std::string Line = Data.substr(0, Data.find("\r\n"));
                const std::string Method = Line.substr(0, Line.find(' '));
                Methods.push_back(Method);
                R.Method = Method == "GET" ? HttpMethod::Get : Method == "POST" ? HttpMethod::Post : Method == "PUT" ? HttpMethod::Put : HttpMethod::Delete;
                R.Url = std::format("http://127.0.0.1:{}{}", Port, Line.substr(Method.size() + 1, Line.rfind(' ') - Method.size() - 1));
                if (const std::size_t A = Data.find("\r\nAuthorization: "); A != std::string::npos) {
                    R.Headers["Authorization"] = Data.substr(A + 17, Data.find("\r\n", A + 2) - A - 17);
                }
                R.Body = HeadEnd == std::string::npos ? std::string() : Data.substr(HeadEnd + 4);
                Result<HttpResponse> Out = Fake.Handle(R);
                const std::string Body = Out ? Out->Body : std::string();
                const std::string Answer = std::format("HTTP/1.1 {} X\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
                                                       Out ? Out->Status : 500, Body.size(), Body);
                send(C, Answer.data(), static_cast<int>(Answer.size()), 0);
                shutdown(C, SD_SEND);
                closesocket(C);
            }
        }
        FakeSpotify& Fake;
        SOCKET Listener = INVALID_SOCKET;
        std::thread Thread;
        std::atomic<bool> bStop{false};
    };
} // namespace

TEST(SpotifyClient, RealHttpClientSendsPutAndDeleteToALoopbackFake) {
    FakeSpotify Fake;
    LoopbackSpotifyServer Server(Fake);
    Fake.AddTrack(Sid("a"), "Alpha", "X");
    Fake.Playlists = {{Sid("po"), "Mine", "me", {Sid("a")}}};
    HttpClient Http{"ytm-tests"};
    SpotifyEndpoints Endpoints{.AccountsBase = Fake.Accounts, .ApiBase = Fake.Base, .bAllowLoopbackHttp = true};
    SpotifyClient C([&](const HttpRequest& R, const std::stop_token& T) { return Http.Send(R, T); }, Endpoints);
    C.SetCredentials(ClientId, "r");
    ASSERT_TRUE(C.SaveTracks({Sid("a")}, {}));
    EXPECT_EQ(Fake.Liked.size(), 1u);
    ASSERT_TRUE(C.RemoveFromPlaylist(Sid("po"), {Sid("a")}, {}));
    EXPECT_TRUE(Fake.FindPlaylist(Sid("po"))->Items.empty()) << "the DELETE carried its JSON body";
    ASSERT_TRUE(C.RemoveSavedTracks({Sid("a")}, {}));
    EXPECT_TRUE(Fake.Liked.empty());
    Result<std::vector<SourceTrack>> Liked = C.GetSavedTracks({});
    ASSERT_TRUE(Liked) << "a GET after a DELETE on a reused handle is a GET again";
    EXPECT_NE(std::ranges::find(Server.Methods, "PUT"), Server.Methods.end());
    EXPECT_NE(std::ranges::find(Server.Methods, "DELETE"), Server.Methods.end());
    EXPECT_EQ(Server.Methods.back(), "GET");
}

// --- Export ---

TEST(SpotifyExport, ParsesYourLibraryAndPlaylistFiles) {
    SourceLibrary Lib;
    ASSERT_TRUE(SpotifyExport::ParseLibraryFile(R"({
        "tracks":[{"artist":"Daft Punk","album":"Discovery","track":"One More Time","uri":"spotify:track:0DiWol3AO6WpXZgp0goxAV"},
                  {"artist":"X","album":"","track":"No Uri"},
                  {"artist":7,"track":["bad"]}],
        "albums":[{"artist":"Daft Punk","album":"Discovery","uri":"spotify:album:2noRn2Aes5aoNVsU6iWThc"}],
        "shows":[{"name":"A podcast"}],
        "artists":[{"name":"Daft Punk","uri":"spotify:artist:4tZwfgrHOc3mvqYlEYSvVi"}],
        "bannedTracks":[]})", Lib));
    ASSERT_EQ(Lib.Liked.size(), 2u);
    EXPECT_EQ(Lib.Liked[0].Id, "0DiWol3AO6WpXZgp0goxAV");
    EXPECT_EQ(Lib.Liked[0].Title, "One More Time");
    EXPECT_TRUE(Lib.Liked[1].Id.empty());
    EXPECT_TRUE(Lib.Liked[1].Key().starts_with("x:"));
    EXPECT_EQ(Lib.Albums.size(), 1u);
    EXPECT_EQ(Lib.Artists.size(), 1u);

    ASSERT_TRUE(SpotifyExport::ParsePlaylistFile(R"({"playlists":[{"name":"Road trip","lastModifiedDate":"2026-01-01","description":"","items":[
        {"track":{"trackName":"Harder","artistName":"Daft Punk","albumName":"Discovery","trackUri":"spotify:track:5W3cjX2J3tjhG8zb6u0qHn"},"episode":null},
        {"track":null,"episode":{"episodeName":"Ep 1"}},
        {"track":null,"localTrack":{"uri":"spotify:local:a:b:c:1"}}]}]})", Lib));
    ASSERT_EQ(Lib.Playlists.size(), 1u);
    EXPECT_EQ(Lib.Playlists[0].Name, "Road trip");
    EXPECT_EQ(Lib.Playlists[0].Tracks.size(), 1u);
    EXPECT_GE(Lib.SkippedRows, 2);
    EXPECT_EQ(SpotifyExport::IdFromUri("spotify:track:../../etc/passwd00000", "track"), "");
    EXPECT_EQ(SpotifyExport::IdFromUri("spotify:album:2noRn2Aes5aoNVsU6iWThc", "track"), "");
}

TEST(SpotifyExport, MalformedFilesAreSkippedNotFatal) {
    SourceLibrary Lib;
    EXPECT_FALSE(SpotifyExport::ParseLibraryFile("{not json", Lib));
    EXPECT_FALSE(SpotifyExport::ParseLibraryFile(std::string(200, '['), Lib)) << "depth limit";
    EXPECT_FALSE(SpotifyExport::ParsePlaylistFile(R"({"playlists":"nope"})", Lib).has_value() && !Lib.Playlists.empty());
    EXPECT_TRUE(Lib.Liked.empty());
}

TEST(SpotifyExport, AFolderWithNonAnsiFileNamesImportsInsteadOfThrowing) {
    // Regression (ADR-0234): the name check used path::string(), which throws on Windows for a
    // character outside the ANSI code page, so picking this folder took the whole app down.
    const std::filesystem::path Dir = TempDir("export-unicode");
    WriteText(Dir / std::filesystem::path(L"日本語 メモ.txt"), "notes");
    WriteText(Dir / "Playlist1.json", R"({"playlists":[{"name":"P","items":[]}]})");
    Result<SourceLibrary> Lib;
    ASSERT_NO_THROW(Lib = SpotifyExport::Import({Dir}));
    ASSERT_TRUE(Lib) << Lib.error().ToString();
    ASSERT_EQ(Lib->Playlists.size(), 1u);
    EXPECT_EQ(Lib->Playlists[0].Name, "P");
}

TEST(SpotifyExport, ImportsAFolderByNameOnly) {
    const std::filesystem::path Dir = TempDir("export");
    WriteText(Dir / "YourLibrary.json", R"({"tracks":[{"artist":"A","album":"B","track":"C","uri":"spotify:track:0DiWol3AO6WpXZgp0goxAV"}]})");
    WriteText(Dir / "Playlist1.json", R"({"playlists":[{"name":"P","items":[{"track":{"trackName":"T","artistName":"A","trackUri":"spotify:track:5W3cjX2J3tjhG8zb6u0qHn"}}]}]})");
    WriteText(Dir / "StreamingHistory0.json", R"([{"trackName":"ignored"}])");
    std::filesystem::create_directories(Dir / "sub");
    WriteText(Dir / "sub" / "Playlist2.json", R"({"playlists":[{"name":"Nested","items":[]}]})");
    Result<SourceLibrary> Lib = SpotifyExport::Import({Dir});
    ASSERT_TRUE(Lib) << Lib.error().ToString();
    EXPECT_EQ(Lib->Origin, SourceOrigin::SpotifyExport);
    EXPECT_EQ(Lib->Liked.size(), 1u);
    ASSERT_EQ(Lib->Playlists.size(), 1u) << "not recursive";
    EXPECT_EQ(Lib->Playlists[0].Name, "P");

    const std::filesystem::path Empty = TempDir("export-empty");
    WriteText(Empty / "notes.txt", "hello");
    EXPECT_EQ(SpotifyExport::Import({Empty}).error().Code, ErrorCode::NotFound);
}
