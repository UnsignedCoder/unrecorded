// MigrationService end to end against fakes: FakeYtm (no YouTube Music account) and FakeSpotify
// (no Spotify), with the real OAuth loopback listener for the sign-in. Every directory is under
// Testing::TestTempDir("ytm-tests-migration"): nothing here touches the real profile or a real account.
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <thread>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include "engine/Public/Migration/MigrationService.h"
#include "engine/Public/Migration/Pkce.h"
#include "tests/engine/Migration/MigrationFakes.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;
using namespace unsignedhx::MigrationTest;
using namespace std::chrono_literals;

namespace {
    const std::string ClientId = "0123456789abcdef0123456789abcdef";

    std::filesystem::path FreshDir(const std::string& Name) {
        const std::filesystem::path Dir = Testing::TestTempDir("ytm-tests-migration") / ("svc-" + Name);
        std::error_code Ec;
        std::filesystem::remove_all(Dir, Ec);
        std::filesystem::create_directories(Dir);
        return Dir;
    }

    std::string ReadAll(const std::filesystem::path& File) {
        std::ifstream In(File, std::ios::binary);
        return {std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>()};
    }

    /** Waits for a command's Done. */
    template <typename T>
    struct Waiter {
        std::shared_ptr<std::promise<Result<T>>> P = std::make_shared<std::promise<Result<T>>>();
        std::future<Result<T>> F = P->get_future();
        std::function<void(Result<T>)> Done() {
            return [P = P](Result<T> R) { P->set_value(std::move(R)); };
        }
        Result<T> Get() {
            if (F.wait_for(60s) != std::future_status::ready) {
                ADD_FAILURE() << "timed out";
                return MakeError(ErrorCode::Timeout, "test timeout");
            }
            return F.get();
        }
    };

    /** Acts as the user's browser: takes the authorize URL and calls the redirect with a code. */
    bool FakeBrowser(const std::string& AuthorizeUrl, const std::string& OverrideState = {}) {
        const auto Param = [&](const std::string& Name) {
            const std::size_t At = AuthorizeUrl.find("&" + Name + "=");
            const std::size_t Start = At + Name.size() + 2;
            return Pkce::FormDecode(AuthorizeUrl.substr(Start, AuthorizeUrl.find('&', Start) - Start));
        };
        const std::string Redirect = Param("redirect_uri");
        const std::string State = OverrideState.empty() ? Param("state") : OverrideState;
        const std::string HostPort = Redirect.substr(7, Redirect.find('/', 7) - 7);
        const std::uint16_t Port = static_cast<std::uint16_t>(std::stoi(HostPort.substr(HostPort.find(':') + 1)));
        std::thread([Port, State] {
            WSADATA Data{};
            WSAStartup(MAKEWORD(2, 2), &Data);
            const SOCKET S = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            sockaddr_in Addr{};
            Addr.sin_family = AF_INET;
            Addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            Addr.sin_port = htons(Port);
            if (connect(S, reinterpret_cast<sockaddr*>(&Addr), sizeof(Addr)) == 0) {
                const std::string Request = "GET /callback?code=auth-code&state=" + Pkce::FormEncode(State) + " HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
                send(S, Request.data(), static_cast<int>(Request.size()), 0);
                char Buffer[1024];
                while (recv(S, Buffer, sizeof(Buffer), 0) > 0) {
                }
            }
            closesocket(S);
            WSACleanup();
        }).detach();
        return true;
    }

    /** A service on fakes, paced fast. */
    struct Harness {
        std::filesystem::path Dir;
        FakeYtm Ytm;
        FakeSpotify Spotify;
        std::unique_ptr<MigrationService> Service;
        std::atomic<int> Published{0};

        explicit Harness(const std::string& Name, const bool bFresh = true) : Dir(bFresh ? FreshDir(Name) : Testing::TestTempDir("ytm-tests-migration") / ("svc-" + Name)) {}

        void Start() {
            MigrationServiceOptions O;
            O.Directory = Dir;
            O.Ytm = &Ytm;
            O.SpotifySend = Spotify.Sender();
            O.KeyProtection = {.bUseTpm = false};
            O.PaceCapacity = 1000;
            O.PaceRefillPerSecond = 1000;
            O.PaceJitter = 0ms;
            O.ErrorBackoff = 50ms;
            O.bStartTicker = false;
            O.OnChanged = [this](const MigrationSnapshot&) { ++Published; };
            Service = std::make_unique<MigrationService>(std::move(O));
        }

        /** Waits until the job stops running in one of the given phases. */
        MigrationSnapshot WaitPhase(std::initializer_list<MigrationPhase> Phases, const std::chrono::seconds Limit = 30s) {
            const auto Deadline = std::chrono::steady_clock::now() + Limit;
            while (std::chrono::steady_clock::now() < Deadline) {
                MigrationSnapshot S = Service->GetSnapshot();
                if (!S.bRunning && std::ranges::find(Phases, S.Phase) != Phases.end()) {
                    return S;
                }
                std::this_thread::sleep_for(10ms);
            }
            ADD_FAILURE() << "phase not reached; now " << MigrationPhaseName(Service->GetSnapshot().Phase);
            return Service->GetSnapshot();
        }

        /**
         * Waits until Done says the snapshot is what the test is after. WaitPhase alone can return
         * in the moment before the worker picks the job up (not running yet, still in the start
         * phase), which made the pause and account-switch checks flaky under load.
         */
        template <typename Pred>
        MigrationSnapshot WaitFor(Pred Done, const std::chrono::seconds Limit = 30s) {
            const auto Deadline = std::chrono::steady_clock::now() + Limit;
            while (std::chrono::steady_clock::now() < Deadline) {
                MigrationSnapshot S = Service->GetSnapshot();
                if (Done(S)) {
                    return S;
                }
                std::this_thread::sleep_for(10ms);
            }
            ADD_FAILURE() << "condition not reached; now " << MigrationPhaseName(Service->GetSnapshot().Phase);
            return Service->GetSnapshot();
        }

        void Connect() {
            Waiter<void> W;
            Service->ConnectSpotify(ClientId, 0, [](const std::string& Url) { return FakeBrowser(Url); }, W.Done());
            Result<void> R = W.Get();
            ASSERT_TRUE(R) << R.error().ToString();
        }
    };

    /** An export folder: 4 liked songs, one playlist, one album, one artist. */
    std::filesystem::path WriteExport(const std::filesystem::path& Dir) {
        const std::filesystem::path Export = Dir / "export";
        std::filesystem::create_directories(Export);
        std::ofstream(Export / "YourLibrary.json") << R"J({"tracks":[
            {"artist":"Band","album":"First","track":"Alpha One","uri":"spotify:track:a000000000000000000000"},
            {"artist":"Band","album":"First","track":"Bravo Two (2011 Remaster)","uri":"spotify:track:b000000000000000000000"},
            {"artist":"Band","album":"First","track":"Charlie Three","uri":"spotify:track:c000000000000000000000"},
            {"artist":"Nobody","album":"","track":"Zulu Unknown","uri":"spotify:track:z000000000000000000000"}],
          "albums":[{"artist":"Band","album":"First","uri":"spotify:album:f000000000000000000000"}],
          "artists":[{"name":"Band","uri":"spotify:artist:r000000000000000000000"}]})J";
        std::ofstream(Export / "Playlist1.json") << R"({"playlists":[{"name":"Road <i>trip</i>","description":"","items":[
            {"track":{"trackName":"Alpha One","artistName":"Band","albumName":"First","trackUri":"spotify:track:a000000000000000000000"}},
            {"track":{"trackName":"Charlie Three","artistName":"Band","albumName":"First","trackUri":"spotify:track:c000000000000000000000"}}]}]})";
        return Export;
    }

    void FillCatalog(FakeYtm& Y) {
        Y.Catalog = {Song(Vid("va"), "Alpha One", "Band", 200, "First"), Song(Vid("vb"), "Bravo Two", "Band", 200, "First"),
                     // Charlie has two plausible but different songs: the user has to choose.
                     Song(Vid("vc1"), "Charlie Three Reprise", "Band", 200), Song(Vid("vc2"), "Charlie Three Interlude", "Band", 210)};
        Card AlbumCard;
        AlbumCard.Kind = ItemKind::Album;
        AlbumCard.Title = "First";
        AlbumCard.BrowseId = "MPREb_first";
        AlbumCard.Artists = {{"UCband", "Band"}};
        Y.AlbumCards = {AlbumCard};
        Album A;
        A.BrowseId = "MPREb_first";
        A.AudioPlaylistId = "OLAK5uy_first";
        A.Title = "First";
        Y.Albums[A.BrowseId] = A;
        Card ArtistCard;
        ArtistCard.Kind = ItemKind::Artist;
        ArtistCard.Title = "Band";
        ArtistCard.BrowseId = "UCband";
        Y.ArtistCards = {ArtistCard};
        Artist R;
        R.ChannelId = "UCband";
        R.Name = "Band";
        Y.Artists["UCband"] = R;
    }

    void ImportExport(Harness& H) {
        Waiter<MigrationSourceSummary> W;
        H.Service->ImportExport({WriteExport(H.Dir)}, W.Done());
        Result<MigrationSourceSummary> R = W.Get();
        ASSERT_TRUE(R) << R.error().ToString();
        EXPECT_EQ(R->Origin, SourceOrigin::SpotifyExport);
        EXPECT_EQ(R->Liked, 4);
        ASSERT_EQ(R->Playlists.size(), 1u);
        EXPECT_EQ(R->Playlists[0].Name, "Road <i>trip</i>");
    }
} // namespace

TEST(MigrationService, ExportToYouTubeMusicWithReviewAndNoCap) {
    Harness H("export");
    FillCatalog(H.Ytm);
    H.Start();
    ImportExport(H);
    MigrationSelection Sel;
    Sel.bAlbums = true;
    Sel.bArtists = true;
    Waiter<void> Started;
    H.Service->StartMigration(Sel, Started.Done());
    ASSERT_TRUE(Started.Get());
    MigrationSnapshot S = H.WaitPhase({MigrationPhase::Review, MigrationPhase::Done});
    EXPECT_EQ(S.Phase, MigrationPhase::Review);
    EXPECT_EQ(S.Counts.Songs, 4);
    EXPECT_EQ(S.Counts.Matched, 2);
    EXPECT_EQ(H.Ytm.Searches.load(), 4) << "each song searched once, even the one in a playlist too";
    EXPECT_TRUE(H.Ytm.Liked.contains(Vid("va")));
    EXPECT_TRUE(H.Ytm.Liked.contains(Vid("vb"))) << "the remaster suffix doesn't stop a match";
    EXPECT_EQ(H.Ytm.Liked.size(), 2u);
    ASSERT_EQ(H.Ytm.Playlists.size(), 1u);
    EXPECT_EQ(H.Ytm.Playlists[0].Title, "Road <i>trip</i>") << "titles are copied as plain text";
    EXPECT_NE(H.Ytm.Playlists[0].Description.find("Imported from Spotify by Unrecorded"), std::string::npos);
    EXPECT_EQ(H.Ytm.IdsOf(H.Ytm.Playlists[0].Id), std::vector<std::string>{Vid("va")});
    EXPECT_TRUE(H.Ytm.SavedAlbums.contains("OLAK5uy_first"));
    EXPECT_TRUE(H.Ytm.Subscribed.contains("UCband"));

    // Review: Charlie is uncertain (two candidates), Zulu was not found.
    std::vector<MigrationReviewItem> Review = H.Service->GetReviewItems();
    ASSERT_EQ(Review.size(), 2u);
    EXPECT_EQ(Review[0].Confidence, MatchConfidence::Uncertain);
    EXPECT_EQ(Review[0].Title, "Charlie Three");
    EXPECT_EQ(Review[1].Confidence, MatchConfidence::NotFound);
    ASSERT_GE(Review[0].Candidates.size(), 2u);
    EXPECT_FALSE(H.Service->ResolveReview(Review[0].Key, "not-a-video-id"));
    ASSERT_TRUE(H.Service->ResolveReview(Review[0].Key, Vid("vc2")));
    ASSERT_TRUE(H.Service->ResolveReview(Review[1].Key, "")); // skip
    // Manual search for a review item goes through the same paced search.
    Waiter<std::vector<MatchCandidate>> Searched;
    H.Service->SearchForReview(Review[0].Key, "Charlie Three Interlude", Searched.Done());
    ASSERT_TRUE(Searched.Get());
    H.Service->ApplyReview();
    S = H.WaitPhase({MigrationPhase::Done});
    EXPECT_TRUE(H.Ytm.Liked.contains(Vid("vc2")));
    EXPECT_EQ(H.Ytm.IdsOf(H.Ytm.Playlists[0].Id), (std::vector<std::string>{Vid("va"), Vid("vc2")}));
    EXPECT_EQ(S.Counts.Skipped, 1);
    EXPECT_TRUE(H.Service->GetReviewItems().empty());

    // A second run of the same selection writes nothing new (verdicts cached, likes and entries found).
    const int WritesBefore = H.Ytm.Writes.load();
    const int SearchesBefore = H.Ytm.Searches.load();
    H.Service->ClearJob();
    Waiter<void> Again;
    H.Service->StartMigration(MigrationSelection{}, Again.Done());
    ASSERT_TRUE(Again.Get());
    H.WaitPhase({MigrationPhase::Done, MigrationPhase::Review});
    EXPECT_EQ(H.Ytm.Searches.load(), SearchesBefore);
    EXPECT_EQ(H.Ytm.Writes.load(), WritesBefore);
    EXPECT_EQ(H.Ytm.Playlists.size(), 1u) << "the earlier playlist is found again by its marker";
}

TEST(MigrationService, ManySongsHaveNoCap) {
    Harness H("nocap");
    H.Start();
    const std::filesystem::path Export = H.Dir / "big";
    std::filesystem::create_directories(Export);
    std::string Tracks;
    for (int I = 0; I < 1500; ++I) {
        Tracks += std::format("{}{{\"artist\":\"Band\",\"track\":\"Song{} Name\",\"uri\":\"spotify:track:{}\"}}", I ? "," : "", I, Sid(std::format("n{}x", I)));
        H.Ytm.Catalog.push_back(Song(Vid(std::format("v{}", I)), std::format("Song{} Name", I), "Band", 200));
    }
    std::ofstream(Export / "YourLibrary.json") << "{\"tracks\":[" << Tracks << "]}";
    Waiter<MigrationSourceSummary> W;
    H.Service->ImportExport({Export}, W.Done());
    ASSERT_TRUE(W.Get());
    Waiter<void> Started;
    H.Service->StartMigration({}, Started.Done());
    ASSERT_TRUE(Started.Get());
    const MigrationSnapshot S = H.WaitPhase({MigrationPhase::Done, MigrationPhase::Review}, 120s);
    EXPECT_EQ(S.Counts.Songs, 1500);
    EXPECT_EQ(H.Ytm.Liked.size(), 1500u);
}

TEST(MigrationService, AJobResumesAfterARestartWithoutDuplicates) {
    {
        Harness H("resume");
        FillCatalog(H.Ytm);
        H.Ytm.FailSearches = 1000; // the matcher never gets far: stop it mid-way
        H.Ytm.FailCode = ErrorCode::NetworkUnavailable;
        H.Start();
        ImportExport(H);
        Waiter<void> Started;
        H.Service->StartMigration({}, Started.Done());
        ASSERT_TRUE(Started.Get());
        // Five transient failures in a row pause the job (it never spins against the account).
        const MigrationSnapshot S = H.WaitFor([](const MigrationSnapshot& X) { return !X.bRunning && X.bPaused; });
        EXPECT_EQ(S.Phase, MigrationPhase::Matching);
        EXPECT_TRUE(S.bPaused);
        EXPECT_FALSE(S.LastError.empty());
        EXPECT_LE(H.Ytm.Searches.load(), 5);
    }
    Harness H("resume", false);
    FillCatalog(H.Ytm);
    H.Start();
    MigrationSnapshot S = H.Service->GetSnapshot();
    EXPECT_EQ(S.Phase, MigrationPhase::Matching) << "the job came back from job.json";
    EXPECT_TRUE(S.bPaused) << "a restored job waits for the user";
    H.Service->Resume();
    S = H.WaitPhase({MigrationPhase::Review, MigrationPhase::Done});
    EXPECT_EQ(H.Ytm.Liked.size(), 2u);
    EXPECT_EQ(H.Ytm.Playlists.size(), 1u);
}

TEST(MigrationService, PauseCancelAndAccountSwitch) {
    Harness H("pause");
    FillCatalog(H.Ytm);
    H.Start();
    ImportExport(H);
    H.Ytm.Account = "account-other";
    Waiter<void> Started;
    H.Service->StartMigration({}, Started.Done());
    ASSERT_TRUE(Started.Get());
    // Started for account-other; switching back to "account" mid-way pauses it before any write.
    {
        std::scoped_lock Lock(H.Ytm.M);
        H.Ytm.Account = "account";
    }
    MigrationSnapshot S = H.WaitFor([](const MigrationSnapshot& X) {
        return (X.bPaused && X.bAccountMismatch) ||
               (!X.bRunning && (X.Phase == MigrationPhase::Review || X.Phase == MigrationPhase::Done));
    });
    if (S.Phase == MigrationPhase::Matching || S.Phase == MigrationPhase::Writing) {
        EXPECT_TRUE(S.bPaused);
        EXPECT_TRUE(S.bAccountMismatch);
    }
    H.Service->Cancel();
    EXPECT_EQ(H.Service->GetSnapshot().Phase, MigrationPhase::Cancelled);
    H.Service->ClearJob();
    EXPECT_EQ(H.Service->GetSnapshot().Phase, MigrationPhase::Idle);

    H.Ytm.bSignedIn = false;
    Waiter<void> Refused;
    H.Service->StartMigration({}, Refused.Done());
    EXPECT_EQ(Refused.Get().error().Code, ErrorCode::NotSignedIn);
}

TEST(MigrationService, ACancelBeforeTheWorkerPicksTheJobUpStaysCancelled) {
    // ADR-0235 (verifying a suspected bug): RunJob's guard checked for a job, a pause and a run in
    // progress, but not the phase. A job cancelled while its run was still queued behind other
    // worker work ran anyway: Next() has nothing to do in Cancelled, and "nothing to do" outside
    // Matching meant Done, so a cancelled migration was saved as finished.
    Harness H("cancel-queued");
    FillCatalog(H.Ytm);
    H.Start();
    ImportExport(H);

    // Hold the single worker on a review search.
    std::promise<void> Entered;
    std::promise<void> Release;
    std::shared_future<void> Released = Release.get_future().share();
    std::atomic<bool> bHeld{false};
    H.Ytm.BeforeSearch = [&Entered, Released, &bHeld] {
        if (!bHeld.exchange(true)) {
            Entered.set_value();
            Released.wait();
        }
    };
    Waiter<std::vector<MatchCandidate>> Search;
    H.Service->SearchForReview("any", "alpha", Search.Done());
    Entered.get_future().wait();

    Waiter<void> Started;
    H.Service->StartMigration({}, Started.Done()); // queues the run behind the search
    ASSERT_TRUE(Started.Get());
    H.Service->Cancel();
    ASSERT_EQ(H.Service->GetSnapshot().Phase, MigrationPhase::Cancelled);

    Release.set_value();
    (void)Search.Get();
    // The worker is FIFO: once a search queued after the run has answered, the run is over.
    Waiter<std::vector<MatchCandidate>> After;
    H.Service->SearchForReview("any", "bravo", After.Done());
    (void)After.Get();
    const MigrationSnapshot S = H.Service->GetSnapshot();
    EXPECT_EQ(S.Phase, MigrationPhase::Cancelled) << "now " << MigrationPhaseName(S.Phase);
    EXPECT_FALSE(S.bRunning);
    EXPECT_EQ(H.Ytm.Writes.load(), 0) << "nothing written for a cancelled migration";
    EXPECT_TRUE(H.Ytm.Liked.empty());
}

TEST(MigrationService, SpotifySignInWithPkceStoresOnlyASealedRefreshToken) {
    Harness H("connect");
    H.Start();
    EXPECT_FALSE(H.Service->GetSnapshot().bSpotifyConnected);
    Waiter<void> Bad;
    H.Service->ConnectSpotify("not-a-client-id", 0, [](const std::string&) { return true; }, Bad.Done());
    EXPECT_EQ(Bad.Get().error().Code, ErrorCode::InvalidArgument);

    // A redirect with someone else's state never connects.
    {
        Waiter<void> Forged;
        H.Service->ConnectSpotify(ClientId, 0, [](const std::string& Url) { return FakeBrowser(Url, "forged-state-0000000000000000000000"); }, Forged.Done());
        std::this_thread::sleep_for(500ms);
        H.Service->CancelConnect();
        EXPECT_EQ(Forged.Get().error().Code, ErrorCode::Cancelled);
        EXPECT_FALSE(H.Service->GetSnapshot().bSpotifyConnected);
    }

    H.Connect();
    MigrationSnapshot S = H.Service->GetSnapshot();
    EXPECT_TRUE(S.bSpotifyConnected);
    EXPECT_EQ(S.SpotifyName, "Test <b>User</b>");
    ASSERT_EQ(H.Spotify.TokenForms.size(), 1u);
    EXPECT_NE(H.Spotify.TokenForms[0].find("code=auth-code"), std::string::npos);
    EXPECT_NE(H.Spotify.TokenForms[0].find("code_verifier="), std::string::npos);
    EXPECT_TRUE(std::filesystem::exists(H.Dir / "spotify.key"));
    for (const char* File : {"spotify.json", "spotify.key", "sync.json", "job.json", "matches.json"}) {
        EXPECT_EQ(ReadAll(H.Dir / File).find("refresh-1"), std::string::npos) << File << " holds the token in the clear";
    }

    // The sealed token survives a restart.
    H.Service.reset();
    H.Start();
    EXPECT_TRUE(H.Service->GetSnapshot().bSpotifyConnected);
    Waiter<MigrationSourceSummary> Loaded;
    H.Spotify.AddTrack(Sid("a"), "Alpha One", "Band");
    H.Spotify.Liked = {Sid("a")};
    H.Service->LoadFromSpotify(Loaded.Done());
    Result<MigrationSourceSummary> Sum = Loaded.Get();
    ASSERT_TRUE(Sum) << Sum.error().ToString();
    EXPECT_EQ(Sum->Liked, 1);
    EXPECT_NE(H.Spotify.TokenForms.back().find("grant_type=refresh_token&refresh_token=refresh-1"), std::string::npos);

    Waiter<void> Gone;
    H.Service->DisconnectSpotify(Gone.Done());
    ASSERT_TRUE(Gone.Get());
    EXPECT_FALSE(H.Service->GetSnapshot().bSpotifyConnected);
    EXPECT_FALSE(std::filesystem::exists(H.Dir / "spotify.key"));
}

namespace {
    /** Spotify liked a, b, d (truth candidates); YouTube Music liked b, c. Both catalogs know every song. */
    void SyncWorld(Harness& H) {
        for (const auto& [N, Title] : std::vector<std::pair<std::string, std::string>>{{"a", "Alpha One"}, {"b", "Bravo Two"}, {"c", "Charlie Three"}, {"d", "Delta Four"}}) {
            H.Spotify.AddTrack(Sid(N), Title, "Band");
            H.Ytm.Catalog.push_back(Song(Vid("v" + N), Title, "Band", 200));
        }
        H.Spotify.Liked = {Sid("a"), Sid("b")};
        H.Ytm.Liked = {Vid("vb"), Vid("vc")};
    }

    void Preview(Harness& H, const SyncStartMode Mode) {
        Waiter<void> W;
        H.Service->PreviewSyncSetup(Mode, {SyncPairSetup{.bLikedSongs = true}}, W.Done());
        Result<void> R = W.Get();
        ASSERT_TRUE(R) << R.error().ToString();
    }

    std::set<std::string> SpotifyLiked(Harness& H) { return {H.Spotify.Liked.begin(), H.Spotify.Liked.end()}; }
} // namespace

TEST(MigrationService, SyncIsOffByDefaultAndCantBeSwitchedOnWithoutASetup) {
    Harness H("sync-off");
    H.Start();
    EXPECT_FALSE(H.Service->GetSnapshot().bSyncEnabled);
    H.Service->SetSyncEnabled(true);
    EXPECT_FALSE(H.Service->GetSnapshot().bSyncEnabled);
    Waiter<void> W;
    H.Service->PreviewSyncSetup(SyncStartMode::SourceIsSpotify, {SyncPairSetup{.bLikedSongs = true}}, W.Done());
    EXPECT_EQ(W.Get().error().Code, ErrorCode::NotSignedIn) << "no Spotify connection, no sync";
}

TEST(MigrationService, SourceOfTruthPreviewChangesNothingUntilConfirmed) {
    Harness H("sync-truth");
    SyncWorld(H);
    H.Start();
    H.Connect();
    Preview(H, SyncStartMode::SourceIsSpotify);
    MigrationSnapshot S = H.Service->GetSnapshot();
    ASSERT_TRUE(S.bSetupPending);
    ASSERT_EQ(S.SetupPairs.size(), 1u);
    EXPECT_EQ(S.SetupPairs[0].PendingAdds, 1);    // add a to YouTube Music
    EXPECT_EQ(S.SetupPairs[0].PendingRemoves, 1); // remove c from YouTube Music
    EXPECT_FALSE(S.bSyncEnabled);
    EXPECT_EQ(H.Ytm.Writes.load(), 0) << "a preview writes nothing";
    EXPECT_EQ(H.Ytm.Liked, (std::set<std::string>{Vid("vb"), Vid("vc")}));
    EXPECT_EQ(SpotifyLiked(H), (std::set<std::string>{Sid("a"), Sid("b")}));

    // Discarding leaves everything as it was.
    H.Service->DiscardSyncSetup();
    EXPECT_FALSE(H.Service->GetSnapshot().bSetupPending);
    Waiter<void> Nothing;
    H.Service->ConfirmSyncSetup(Nothing.Done());
    EXPECT_FALSE(Nothing.Get());

    Preview(H, SyncStartMode::SourceIsSpotify);
    Waiter<void> Confirmed;
    H.Service->ConfirmSyncSetup(Confirmed.Done());
    ASSERT_TRUE(Confirmed.Get());
    EXPECT_EQ(H.Ytm.Liked, (std::set<std::string>{Vid("va"), Vid("vb")})) << "YouTube Music now matches Spotify";
    EXPECT_EQ(SpotifyLiked(H), (std::set<std::string>{Sid("a"), Sid("b")})) << "the source is untouched";
    S = H.Service->GetSnapshot();
    EXPECT_TRUE(S.bSyncEnabled);
    ASSERT_EQ(S.Pairs.size(), 1u);
    EXPECT_EQ(S.Pairs[0].Linked, 2);
    EXPECT_TRUE(std::filesystem::exists(H.Dir / "snapshots")) << "a snapshot of both sides before the removal";

    // Two-way from here: a song added on Spotify reaches YouTube Music; one removed on YouTube Music leaves Spotify.
    H.Spotify.Liked.insert(H.Spotify.Liked.begin(), Sid("d"));
    {
        std::scoped_lock Lock(H.Ytm.M);
        H.Ytm.Liked.erase(Vid("vb"));
    }
    Waiter<void> Synced;
    H.Service->SyncNow(Synced.Done());
    ASSERT_TRUE(Synced.Get());
    EXPECT_TRUE(H.Ytm.Liked.contains(Vid("vd")));
    EXPECT_EQ(SpotifyLiked(H), (std::set<std::string>{Sid("a"), Sid("d")}));
    S = H.Service->GetSnapshot();
    EXPECT_TRUE(S.Pairs[0].bCanUndo);

    // Undo puts both sides back as they were before that sync.
    Waiter<void> Undone;
    H.Service->UndoLastSync("liked", Undone.Done());
    ASSERT_TRUE(Undone.Get());
    EXPECT_FALSE(H.Ytm.Liked.contains(Vid("vd")));
    EXPECT_TRUE(SpotifyLiked(H).contains(Sid("b")));

    // The off switch: nothing syncs while it is off.
    H.Service->SetSyncEnabled(false);
    H.Spotify.Liked.insert(H.Spotify.Liked.begin(), Sid("c"));
    Waiter<void> Off;
    H.Service->SyncNow(Off.Done());
    EXPECT_FALSE(Off.Get());
    EXPECT_FALSE(H.Ytm.Liked.contains(Vid("vc")));
}

TEST(MigrationService, MergeModeAfterAMigrationNeverRemoves) {
    Harness H("sync-merge");
    SyncWorld(H);
    H.Start();
    H.Connect();
    Preview(H, SyncStartMode::Merge);
    const MigrationSnapshot S = H.Service->GetSnapshot();
    ASSERT_EQ(S.SetupPairs.size(), 1u);
    EXPECT_EQ(S.SetupPairs[0].PendingRemoves, 0);
    EXPECT_EQ(S.SetupPairs[0].PendingAdds, 2); // a to YouTube Music, c to Spotify
    Waiter<void> Confirmed;
    H.Service->ConfirmSyncSetup(Confirmed.Done());
    ASSERT_TRUE(Confirmed.Get());
    EXPECT_EQ(H.Ytm.Liked, (std::set<std::string>{Vid("va"), Vid("vb"), Vid("vc")}));
    EXPECT_EQ(SpotifyLiked(H), (std::set<std::string>{Sid("a"), Sid("b"), Sid("c")}));
}

TEST(MigrationService, TheMassChangeGuardHoldsBackABigRemoval) {
    Harness H("sync-guard");
    for (int I = 0; I < 40; ++I) {
        const std::string N = std::format("g{}x", I);
        H.Spotify.AddTrack(Sid(N), std::format("Guard{} Song", I), "Band");
        H.Spotify.Liked.push_back(Sid(N));
        H.Ytm.Catalog.push_back(Song(Vid(N), std::format("Guard{} Song", I), "Band", 200));
        H.Ytm.Liked.insert(Vid(N));
    }
    H.Start();
    H.Connect();
    Preview(H, SyncStartMode::Merge);
    Waiter<void> Confirmed;
    H.Service->ConfirmSyncSetup(Confirmed.Done());
    ASSERT_TRUE(Confirmed.Get());
    ASSERT_EQ(H.Service->GetSnapshot().Pairs[0].Linked, 40);

    // YouTube Music suddenly reads as empty (a failed read, or the user cleared it): nothing is removed from Spotify.
    {
        std::scoped_lock Lock(H.Ytm.M);
        H.Ytm.Liked.clear();
    }
    Waiter<void> Synced;
    H.Service->SyncNow(Synced.Done());
    ASSERT_TRUE(Synced.Get());
    MigrationSnapshot S = H.Service->GetSnapshot();
    EXPECT_EQ(S.Pairs[0].Status, "needs_confirmation");
    EXPECT_EQ(S.Pairs[0].PendingRemoves, 40);
    EXPECT_EQ(H.Spotify.Liked.size(), 40u);

    // Polls skip a held pair; declining pauses it.
    Waiter<void> Again;
    H.Service->SyncNow(Again.Done());
    ASSERT_TRUE(Again.Get());
    EXPECT_EQ(H.Spotify.Liked.size(), 40u);
    Waiter<void> Declined;
    H.Service->ResolvePending("liked", false, Declined.Done());
    ASSERT_TRUE(Declined.Get());
    S = H.Service->GetSnapshot();
    EXPECT_EQ(S.Pairs[0].Status, "paused");
    EXPECT_EQ(H.Spotify.Liked.size(), 40u);
}

TEST(MigrationService, ADryRunPreviewAppliesNothing) {
    Harness H("sync-dry");
    SyncWorld(H);
    H.Start();
    H.Connect();
    Preview(H, SyncStartMode::Merge);
    Waiter<void> Confirmed;
    H.Service->ConfirmSyncSetup(Confirmed.Done());
    ASSERT_TRUE(Confirmed.Get());
    H.Spotify.Liked.insert(H.Spotify.Liked.begin(), Sid("d"));
    const int Writes = H.Ytm.Writes.load();
    Waiter<void> Dry;
    H.Service->PreviewSyncNow(Dry.Done());
    ASSERT_TRUE(Dry.Get());
    EXPECT_EQ(H.Ytm.Writes.load(), Writes);
    EXPECT_FALSE(H.Ytm.Liked.contains(Vid("vd")));
    EXPECT_EQ(H.Service->GetSnapshot().Pairs[0].PendingAdds, 1);
}

// --- Own-code exploit review 2026-11-28: partial reads and account swaps never turn into removals ---

namespace {
    /** 19 songs liked on both sides (below the guard's 20-song share rule), merged and synced. */
    void SmallSyncedWorld(Harness& H) {
        for (int I = 0; I < 19; ++I) {
            const std::string N = std::format("s{}x", I);
            H.Spotify.AddTrack(Sid(N), std::format("Small{} Song", I), "Band");
            H.Spotify.Liked.push_back(Sid(N));
            H.Ytm.Catalog.push_back(Song(Vid(N), std::format("Small{} Song", I), "Band", 200));
            H.Ytm.Liked.insert(Vid(N));
        }
        H.Spotify.PageSize = 10;
        H.Start();
        H.Connect();
        Preview(H, SyncStartMode::Merge);
        Waiter<void> Confirmed;
        H.Service->ConfirmSyncSetup(Confirmed.Done());
        ASSERT_TRUE(Confirmed.Get());
        ASSERT_EQ(H.Service->GetSnapshot().Pairs[0].Linked, 19);
    }

    void SyncOnce(Harness& H) {
        Waiter<void> Synced;
        H.Service->SyncNow(Synced.Done());
        ASSERT_TRUE(Synced.Get());
    }
} // namespace

TEST(MigrationService, APartialSpotifyReadRemovesNothingFromYouTubeMusic) {
    Harness H("sync-partial-spotify");
    SmallSyncedWorld(H);
    // The user unlikes one song, and the next read stops after the first page (a next link off the host).
    H.Spotify.Liked.erase(H.Spotify.Liked.begin());
    H.Spotify.bOffHostNext = true;
    SyncOnce(H);
    EXPECT_EQ(H.Ytm.Liked.size(), 19u) << "the 9 unread songs must not read as removed (nor the real one, until a whole read)";
    MigrationSnapshot S = H.Service->GetSnapshot();
    EXPECT_EQ(S.Pairs[0].Status, "error");
    EXPECT_EQ(S.Pairs[0].Linked, 19) << "the baseline is untouched";

    // A whole read applies the one real removal.
    H.Spotify.bOffHostNext = false;
    SyncOnce(H);
    EXPECT_EQ(H.Ytm.Liked.size(), 18u);
}

TEST(MigrationService, APartialYouTubeMusicReadRemovesNothingFromSpotify) {
    Harness H("sync-partial-ytm");
    SmallSyncedWorld(H);
    {
        std::scoped_lock Lock(H.Ytm.M);
        for (int I = 0; I < 9; ++I) {
            H.Ytm.Liked.erase(Vid(std::format("s{}x", I)));
        }
    }
    H.Ytm.bLikedComplete = false; // the library's liked songs stopped at a failed continuation
    SyncOnce(H);
    EXPECT_EQ(H.Spotify.Liked.size(), 19u);
    EXPECT_EQ(H.Service->GetSnapshot().Pairs[0].Status, "error");
}

// ADR-0234: RefreshLibrary now honours the stop token. A refresh that ends cancelled must end the
// pass too, before the half-refreshed library is compared with Spotify.
TEST(MigrationService, ACancelledLibraryRefreshEndsThePassBeforeAnythingIsApplied) {
    Harness H("sync-refresh-cancelled");
    SmallSyncedWorld(H);
    {
        std::scoped_lock Lock(H.Ytm.M);
        H.Ytm.Liked.erase(Vid("s0x"));
    }
    H.Ytm.RefreshFails = ErrorCode::Cancelled;
    Waiter<void> Synced;
    H.Service->SyncNow(Synced.Done());
    (void)Synced.Get();
    EXPECT_EQ(H.Spotify.Liked.size(), 19u) << "nothing may be applied from a library the refresh never finished";

    H.Ytm.RefreshFails = ErrorCode::None;
    SyncOnce(H);
    EXPECT_EQ(H.Spotify.Liked.size(), 18u) << "the next whole pass applies the real removal";
}

TEST(MigrationService, ASyncNeverRunsAgainstAnotherSpotifyAccount) {
    Harness H("sync-other-spotify");
    SmallSyncedWorld(H);
    // The user connects a different Spotify account, with a different (small) library.
    H.Spotify.UserId = "someone-else";
    H.Spotify.AddTrack(Sid("o1"), "Other One", "Else");
    H.Spotify.Liked = {Sid("o1")};
    H.Connect();
    SyncOnce(H);
    EXPECT_EQ(H.Ytm.Liked.size(), 19u) << "the old baseline must not read as 19 removals on the new account";
    EXPECT_EQ(H.Spotify.Liked, std::vector<std::string>{Sid("o1")});
    MigrationSnapshot S = H.Service->GetSnapshot();
    EXPECT_EQ(S.Pairs[0].Status, "paused");
    EXPECT_NE(S.Pairs[0].StatusText.find("another Spotify account"), std::string::npos);

    // It survives a restart (sync.json remembers the Spotify user).
    H.Service.reset();
    H.Start();
    SyncOnce(H);
    EXPECT_EQ(H.Ytm.Liked.size(), 19u);
}

TEST(MigrationService, AHeldPlanIsNeverAppliedToAnotherAccount) {
    Harness H("sync-held-other");
    for (int I = 0; I < 40; ++I) {
        const std::string N = std::format("h{}x", I);
        H.Spotify.AddTrack(Sid(N), std::format("Held{} Song", I), "Band");
        H.Spotify.Liked.push_back(Sid(N));
        H.Ytm.Catalog.push_back(Song(Vid(N), std::format("Held{} Song", I), "Band", 200));
        H.Ytm.Liked.insert(Vid(N));
    }
    H.Start();
    H.Connect();
    Preview(H, SyncStartMode::Merge);
    Waiter<void> Confirmed;
    H.Service->ConfirmSyncSetup(Confirmed.Done());
    ASSERT_TRUE(Confirmed.Get());
    {
        std::scoped_lock Lock(H.Ytm.M);
        H.Ytm.Liked.clear();
    }
    SyncOnce(H);
    ASSERT_EQ(H.Service->GetSnapshot().Pairs[0].Status, "needs_confirmation");
    {
        std::scoped_lock Lock(H.Ytm.M);
        H.Ytm.Account = "another-account";
    }
    Waiter<void> Applied;
    H.Service->ResolvePending("liked", true, Applied.Done());
    EXPECT_FALSE(Applied.Get()) << "a plan for one account is refused on another";
    EXPECT_EQ(H.Spotify.Liked.size(), 40u);
}
