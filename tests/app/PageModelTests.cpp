#include <atomic>
#include <chrono>
#include <set>
#include <thread>

#include <QSignalSpy>
#include <QtTest>

#include "app/Public/Bridge/BridgeSupport.h"
#include "app/Public/Models/ArtistPageModel.h"
#include "app/Public/Models/CollectionPageModel.h"
#include "engine/Public/Library/LibraryCache.h"

using namespace unsignedhx;

namespace {
    Track Song(const char* Id, const char* Title, const char* Artist, const char* SetId = "", const char* Album = "Album") {
        return Track{.VideoId = Id, .Title = Title, .Artists = {{"UC1", Artist}}, .Album = {"MPREb_1", Album}, .DurationSeconds = 180,
                     .DurationLabel = "3:00", .SetVideoId = SetId};
    }

    std::vector<Track> Playlist4() {
        return {Song("aaaaaaaaaaa", "Crazy in Love", "Beyoncé", "S1"), Song("bbbbbbbbbbb", "Halo", "Beyoncé", "S2"),
                Song("ccccccccccc", "Umbrella", "Rihanna", "S3", "Good Girl Gone Bad"), Song("ddddddddddd", "Énergie", "Aya Nakamura", "S4")};
    }

    QVariantMap OwnedHeader() {
        return {{"kind", "playlist"}, {"title", "Road Trip"}, {"playlistId", "PL123"}, {"owned", true}, {"privacy", "PRIVATE"}, {"trackCount", 4}};
    }

    QStringList Titles(const CollectionPageModel& Model) {
        QStringList Out;
        for (int I = 0; I < Model.rowCount(); ++I) {
            Out << Model.get(I).value("title").toString();
        }
        return Out;
    }

    /** Tracks "<Prefix>0".."<Prefix>N-1" with 11-character video ids (Prefix + zero-padded index). */
    std::vector<Track> Many(const int Count, const std::string& Prefix, const int Start = 0) {
        std::vector<Track> Out;
        for (int I = Start; I < Start + Count; ++I) {
            std::string Id = Prefix + std::to_string(I);
            Id.insert(Prefix.size(), 11 - std::min<std::size_t>(11, Id.size()), '0');
            Out.push_back(Track{.VideoId = Id, .Title = Prefix + " song " + std::to_string(I), .Artists = {{"UC1", I % 10 == 7 ? "Sade" : "Band"}},
                                .DurationSeconds = 200});
        }
        return Out;
    }

    /**
     * A long playlist served like the engine does: a first batch, then continuation batches
     * answered on another thread. Counts requests and how many are ever in flight at once.
     */
    struct FakeLongPlaylist {
        int Total = 300;
        int BatchSize = 100;
        int HeaderCount = 300;
        std::string Prefix = "t";
        std::atomic<int> Loads{0};
        std::atomic<int> Continuations{0};
        std::atomic<int> InFlight{0};
        std::atomic<int> MaxInFlight{0};
        std::atomic<int> FailAt{-1}; ///< continuation number that fails once (-1 = none)

        QVariantMap Header() const {
            return {{"kind", "playlist"}, {"title", "Long"}, {"playlistId", "PLlong"}, {"trackCount", HeaderCount}, {"owned", false}};
        }
        void Install(CollectionStore& Store) {
            Store.SetLoader([this](const QString&, const QString&, std::function<void(Result<CollectionLoaded>)> Done) {
                ++Loads;
                Done(CollectionLoaded{Header(), Many(std::min(BatchSize, Total), Prefix), Total > BatchSize ? "c" + std::to_string(BatchSize) : ""});
            });
            Store.SetContinuation([this](const std::string& Token, std::function<void(Result<CollectionBatch>)> Done) {
                const int Now = ++InFlight;
                MaxInFlight = std::max(MaxInFlight.load(), Now);
                const int Number = ++Continuations;
                std::thread([this, Token, Done, Number] {
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    --InFlight;
                    if (Number == FailAt) {
                        FailAt = -1;
                        Done(MakeError(ErrorCode::HttpError, "429"));
                        return;
                    }
                    const int From = std::stoi(Token.substr(1));
                    const int Count = std::min(BatchSize, Total - From);
                    const std::string Next = From + Count < Total ? "c" + std::to_string(From + Count) : "";
                    Done(CollectionBatch{Many(Count, Prefix, From), Next});
                }).detach();
            });
            Store.SetLibraryLookup([](const QString&, const QString&) { return std::optional<CollectionLoaded>{}; });
            Store.SetQueueExtender([](QueueContext::Kind, const std::string&, const std::vector<Track>&) { return false; });
        }
    };
} // namespace

/** Phase 7 page models (7.4, 7.5, 7.7, 7.8): no engine, no network, no account; every engine call is injected. */
class PageModelTests : public QObject {
    Q_OBJECT

private slots:
    void LocalFilterFoldsCaseAndDiacriticsAndNeedsEveryWord() {
        const std::vector<Track> Tracks = Playlist4();
        QCOMPARE(CollectionPageModel::Fold(QStringLiteral("Beyoncé ÉNERGIE")), QStringLiteral("beyonce energie"));
        QCOMPARE(CollectionPageModel::FilterTracks(Tracks, QStringLiteral("beyonce")), (std::vector<int>{0, 1}));
        QCOMPARE(CollectionPageModel::FilterTracks(Tracks, QStringLiteral("  BEYONCE   halo ")), (std::vector<int>{1}));
        QCOMPARE(CollectionPageModel::FilterTracks(Tracks, QStringLiteral("energie")), (std::vector<int>{3}));
        QCOMPARE(CollectionPageModel::FilterTracks(Tracks, QStringLiteral("good girl")), (std::vector<int>{2})); // album name
        QVERIFY(CollectionPageModel::FilterTracks(Tracks, QStringLiteral("zzz")).empty());
    }

    void FilterUsesTheLibrarySearchForSyncedPlaylists() {
        CollectionPageModel Model;
        QString AskedQuery, AskedPlaylist;
        Model.SetLocalSearch([&](const QString& Query, const QString& PlaylistId) -> std::optional<std::vector<LibraryHit>> {
            AskedQuery = Query;
            AskedPlaylist = PlaylistId;
            // Relevance order from the SearchEngine; the synced copy's position 0 drifted (an edit since the sync).
            const std::vector<Track> Tracks = Playlist4();
            return std::vector<LibraryHit>{{Tracks[3], "PL123", 3, 2.0}, {Tracks[0], "PL123", 2, 1.5}, {Tracks[3], "PL123", 3, 1.0}};
        });
        Model.Show(OwnedHeader(), Playlist4());
        QCOMPARE(Model.rowCount(), 4);
        Model.SetFilter(QStringLiteral("typo-tolerant query"));
        QCOMPARE(AskedQuery, QStringLiteral("typo-tolerant query"));
        QCOMPARE(AskedPlaylist, QStringLiteral("PL123"));
        QCOMPARE(Model.GetFilterSource(), QStringLiteral("library"));
        // Mapped by video id, de-duplicated, shown in playlist order.
        QCOMPARE(Titles(Model), (QStringList{"Crazy in Love", "Énergie"}));
        QCOMPARE(Model.get(1).value("sourceIndex").toInt(), 3);
        QCOMPARE(Model.GetTotalCount(), 4);
        Model.SetFilter({});
        QCOMPARE(Model.rowCount(), 4);
        QCOMPARE(Model.GetFilterSource(), QString());
    }

    void FilterFallsBackToThePageForPlaylistsOutsideTheLibraryAndAlbums() {
        CollectionPageModel Model;
        int LibraryCalls = 0;
        Model.SetLocalSearch([&](const QString&, const QString&) -> std::optional<std::vector<LibraryHit>> {
            ++LibraryCalls;
            return std::nullopt; // not in the synced library
        });
        Model.Show({{"kind", "playlist"}, {"playlistId", "RDCLAK5uy_x"}}, Playlist4());
        Model.SetFilter(QStringLiteral("rihanna"));
        QCOMPARE(LibraryCalls, 1);
        QCOMPARE(Model.GetFilterSource(), QStringLiteral("page"));
        QCOMPARE(Titles(Model), QStringList{"Umbrella"});

        CollectionPageModel Album;
        Album.SetLocalSearch([&](const QString&, const QString&) -> std::optional<std::vector<LibraryHit>> {
            ++LibraryCalls;
            return std::vector<LibraryHit>{};
        });
        Album.SetKind(QStringLiteral("album")); // no loader result needed: Show below
        Album.Show({{"kind", "album"}, {"playlistId", "OLAK5uy_x"}}, Playlist4());
        Album.SetFilter(QStringLiteral("halo"));
        QCOMPARE(LibraryCalls, 1); // albums never ask the library
        QCOMPARE(Titles(Album), QStringList{"Halo"});
    }

    void OwnerEditsApplyAtOnceAndSendTheRightMutations() {
        CollectionPageModel Model;
        Model.SetSignedInCheck([] { return true; });
        std::vector<std::vector<PlaylistEdit>> Sent;
        Model.SetMutator([&](const QString& PlaylistId, std::vector<PlaylistEdit> Edits, std::function<void(Result<void>)> Done) {
            QCOMPARE(PlaylistId, QStringLiteral("PL123"));
            Sent.push_back(std::move(Edits));
            Done({});
        });
        Model.Show(OwnedHeader(), Playlist4());
        QVERIFY(Model.IsEditable());

        Model.removeAt(1); // Halo
        QCOMPARE(Titles(Model), (QStringList{"Crazy in Love", "Umbrella", "Énergie"}));
        QCOMPARE(Model.GetHeader().value("trackCount").toInt(), 3);
        QCOMPARE(Sent.back().at(0).Action, PlaylistEdit::Kind::RemoveVideo);
        QCOMPARE(Sent.back().at(0).VideoId, std::string("bbbbbbbbbbb"));
        QCOMPARE(Sent.back().at(0).SetVideoId, std::string("S2"));

        Model.move(0, 1); // Crazy in Love after Umbrella, i.e. before Énergie
        QCOMPARE(Titles(Model), (QStringList{"Umbrella", "Crazy in Love", "Énergie"}));
        QCOMPARE(Sent.back().at(0).Action, PlaylistEdit::Kind::MoveBefore);
        QCOMPARE(Sent.back().at(0).SetVideoId, std::string("S1"));
        QCOMPARE(Sent.back().at(0).BeforeSetVideoId, std::string("S4"));

        Model.move(0, 2); // to the end: "before" nothing
        QCOMPARE(Sent.back().at(0).BeforeSetVideoId, std::string());

        Model.rename(QStringLiteral("  Summer  "));
        QCOMPARE(Model.GetHeader().value("title").toString(), QStringLiteral("Summer"));
        QCOMPARE(Sent.back().at(0).Action, PlaylistEdit::Kind::Rename);
        QCOMPARE(Sent.back().at(0).Value, std::string("Summer"));

        Model.setPrivacy(QStringLiteral("PUBLIC"));
        QCOMPARE(Sent.back().at(0).Value, std::string("PUBLIC"));
        const std::size_t Before = Sent.size();
        Model.setPrivacy(QStringLiteral("EVERYONE")); // not a privacy value
        Model.rename(QStringLiteral("   "));
        QCOMPARE(Sent.size(), Before);
    }

    void AFailedEditReloadsAndSaysWhy() {
        CollectionPageModel Model;
        Model.SetSignedInCheck([] { return true; });
        int Loads = 0;
        Model.SetLoader([&](const QString&, const QString&, std::function<void(Result<CollectionPageModel::Loaded>)> Done) {
            ++Loads;
            Done(CollectionPageModel::Loaded{OwnedHeader(), Playlist4()});
        });
        Model.SetMutator([](const QString&, std::vector<PlaylistEdit>, std::function<void(Result<void>)> Done) {
            std::thread([Done] { Done(MakeError(ErrorCode::HttpError, "403")); }).detach(); // a worker thread, like the engine
        });
        Model.SetKind(QStringLiteral("playlist"));
        Model.SetSourceId(QStringLiteral("PL123"));
        QTRY_COMPARE(Model.rowCount(), 4);
        const int LoadsBefore = Loads;
        QSignalSpy Toasts(&Model, &CollectionPageModel::toast);
        Model.removeAt(0);
        QCOMPARE(Model.rowCount(), 3); // optimistic
        QTRY_COMPARE(Toasts.count(), 1);
        QVERIFY(Toasts.at(0).at(0).toString().contains(QStringLiteral("403")));
        QTRY_COMPARE(Model.rowCount(), 4); // reloaded from the server's truth
        QCOMPARE(Loads, LoadsBefore + 1);
    }

    void EditsNeedOwnershipSignInAndNoFilterForMoves() {
        int Calls = 0;
        const auto Count = [&](const QString&, std::vector<PlaylistEdit>, std::function<void(Result<void>)> Done) {
            ++Calls;
            Done({});
        };
        CollectionPageModel NotOwned;
        NotOwned.SetMutator(Count);
        NotOwned.SetSignedInCheck([] { return true; });
        NotOwned.Show({{"kind", "playlist"}, {"playlistId", "PL9"}, {"owned", false}}, Playlist4());
        NotOwned.removeAt(0);
        NotOwned.rename(QStringLiteral("x"));
        QCOMPARE(NotOwned.rowCount(), 4);

        CollectionPageModel SignedOut;
        SignedOut.SetMutator(Count);
        SignedOut.SetSignedInCheck([] { return false; });
        SignedOut.Show(OwnedHeader(), Playlist4());
        QVERIFY(!SignedOut.IsEditable());
        SignedOut.removeAt(0);

        CollectionPageModel Filtered;
        Filtered.SetMutator(Count);
        Filtered.SetSignedInCheck([] { return true; });
        Filtered.Show(OwnedHeader(), Playlist4());
        Filtered.SetFilter(QStringLiteral("beyonce"));
        Filtered.move(0, 1);
        QCOMPARE(Calls, 0);
        Filtered.removeAt(1); // removing a filtered row targets the right track
        QCOMPARE(Calls, 1);
        Filtered.SetFilter({});
        QCOMPARE(Titles(Filtered), (QStringList{"Crazy in Love", "Umbrella", "Énergie"}));
    }

    void DownloadQueuesOnlyMissingTracksAndCountsPins() {
        CollectionPageModel Model;
        std::set<std::string> Pinned{"bbbbbbbbbbb"};
        std::vector<std::string> Queued;
        Model.SetSignedInCheck([] { return true; });
        Model.SetDownloader({.Download = [&](const std::vector<std::string>& Ids) { Queued = Ids; },
                             .Remove = [&](const std::vector<std::string>& Ids) { for (const auto& Id : Ids) { Pinned.erase(Id); } },
                             .IsDownloaded = [&](const std::string& Id) { return Pinned.contains(Id); },
                             .IsPending = [&](const std::string& Id) { return std::ranges::find(Queued, Id) != Queued.end() && !Pinned.contains(Id); }});
        std::vector<Track> Tracks = Playlist4();
        Tracks[3].bIsAvailable = false; // greyed out: never queued
        Model.Show(OwnedHeader(), Tracks);
        QCOMPARE(Model.GetDownloadedCount(), 1);
        QVERIFY(Model.get(1).value("downloaded").toBool());

        Model.download();
        QCOMPARE(Queued, (std::vector<std::string>{"aaaaaaaaaaa", "ccccccccccc"}));
        QVERIFY(Model.IsDownloading());

        Model.removeDownload();
        QTRY_COMPARE(Model.GetDownloadedCount(), 0);
    }

    void DownloadSignedOutOnlyExplains() {
        CollectionPageModel Model;
        bool bCalled = false;
        Model.SetSignedInCheck([] { return false; });
        Model.SetDownloader({.Download = [&](const std::vector<std::string>&) { bCalled = true; }});
        Model.Show(OwnedHeader(), Playlist4());
        QSignalSpy Toasts(&Model, &CollectionPageModel::toast);
        Model.download();
        QVERIFY(!bCalled);
        QCOMPARE(Toasts.count(), 1);
    }

    // --- Full playlists (7.7, ADR-0037) ---

    void FirstBatchShowsAtOnceAndTheRestStreamsInOneRequestAtATime() {
        CollectionStore Store;
        FakeLongPlaylist Ytm;
        Ytm.Total = Ytm.HeaderCount = 5200; // a very long playlist: 52 batches
        Ytm.Install(Store);
        CollectionPageModel Model;
        Model.SetStore(&Store);
        QSignalSpy Inserts(&Model, &QAbstractItemModel::rowsInserted);
        QSignalSpy Resets(&Model, &QAbstractItemModel::modelReset);
        Model.SetKind(QStringLiteral("playlist"));
        Model.SetSourceId(QStringLiteral("PLlong"));
        QTRY_COMPARE(Model.rowCount(), 100); // the first batch, before any continuation lands
        QVERIFY(Model.IsLoadingAll());
        QVERIFY(!Model.IsComplete());
        QCOMPARE(Model.GetExpectedCount(), 5200);
        const int ResetsAfterFirst = Resets.count();

        QTRY_VERIFY_WITH_TIMEOUT(Model.IsComplete(), 20000);
        QCOMPARE(Model.rowCount(), 5200);
        QCOMPARE(Model.GetTotalCount(), 5200);
        QVERIFY(!Model.IsLoadingAll());
        QCOMPARE(Ytm.Loads.load(), 1);
        QCOMPARE(Ytm.Continuations.load(), 51);
        QCOMPARE(Ytm.MaxInFlight.load(), 1);     // sequential, never a parallel burst
        QCOMPARE(Inserts.count(), 51);           // one batched insert per continuation
        QCOMPARE(Resets.count(), ResetsAfterFirst); // appends never reset the view
        QCOMPARE(Model.get(5199).value("sourceIndex").toInt(), 5199);
        QCOMPARE(Model.GetHeader().value("trackCount").toInt(), 5200);
        QVERIFY(!Model.GetHeader().value("durationLabel").toString().isEmpty()); // filled from every track
    }

    void TheFilterCoversBatchesThatArriveLater() {
        CollectionStore Store;
        FakeLongPlaylist Ytm;
        Ytm.Install(Store);
        CollectionPageModel Model;
        Model.SetStore(&Store);
        Model.SetKind(QStringLiteral("playlist"));
        Model.SetSourceId(QStringLiteral("PLlong"));
        QTRY_VERIFY(Model.rowCount() >= 100);
        Model.SetFilter(QStringLiteral("SADE")); // every 10th track, folded
        QTRY_VERIFY(Model.IsComplete());
        QCOMPARE(Model.rowCount(), 30);
        QCOMPARE(Model.GetFilterSource(), QStringLiteral("page"));
        QCOMPARE(Model.get(29).value("sourceIndex").toInt(), 297);
        Model.SetFilter({});
        QCOMPARE(Model.rowCount(), 300);
    }

    void ReopeningIsInstantFromMemoryAndAnUnchangedRefreshCostsOneRequest() {
        CollectionStore Store;
        Store.SetRefreshIntervalMs(0);
        FakeLongPlaylist Ytm;
        Ytm.Install(Store);
        {
            CollectionPageModel First;
            First.SetStore(&Store);
            First.SetKind(QStringLiteral("playlist"));
            First.SetSourceId(QStringLiteral("PLlong"));
            QTRY_VERIFY(First.IsComplete());
        }
        const int ContinuationsBefore = Ytm.Continuations;
        CollectionPageModel Again;
        Again.SetStore(&Store);
        Again.SetKind(QStringLiteral("playlist"));
        Again.SetSourceId(QStringLiteral("PLlong"));
        QCOMPARE(Again.rowCount(), 300); // synchronously: no waiting on the network
        QTRY_COMPARE(Ytm.Loads.load(), 2);  // a background refresh of the first batch...
        QTRY_VERIFY(!Store.Find(CollectionStore::KeyOf("playlist", "PLlong"))->bRefreshing);
        QCOMPARE(Ytm.Continuations.load(), ContinuationsBefore); // ...that saw no change, so nothing else
        QCOMPARE(Again.rowCount(), 300);
    }

    void ARefreshThatFindsChangesSwapsTheNewListInAtTheEnd() {
        CollectionStore Store;
        Store.SetRefreshIntervalMs(0);
        FakeLongPlaylist Ytm;
        Ytm.Install(Store);
        // The synced library has an older, shorter copy of this playlist.
        Store.SetLibraryLookup([&](const QString&, const QString&) {
            QVariantMap H = Ytm.Header();
            H.insert("trackCount", 4);
            return std::optional<CollectionLoaded>{CollectionLoaded{H, Playlist4(), {}}};
        });
        CollectionPageModel Model;
        Model.SetStore(&Store);
        QSignalSpy Inserts(&Model, &QAbstractItemModel::rowsInserted);
        Model.SetKind(QStringLiteral("playlist"));
        Model.SetSourceId(QStringLiteral("PLlong"));
        QCOMPARE(Model.rowCount(), 4); // the library copy, at once
        QVERIFY(Model.IsComplete());
        QTRY_COMPARE(Model.rowCount(), 300); // swapped in whole once the refresh had every batch
        QCOMPARE(Inserts.count(), 0);         // the stale list never grew mid-refresh
        QCOMPARE(Ytm.Continuations.load(), 2);
        QCOMPARE(Model.GetHeader().value("trackCount").toInt(), 300);
    }

    void AShortLibraryCopyShowsAtOnceAndThenLoadsInFull() {
        // Synced before the continuation fix: 100 of 300 tracks, header says 300. Seen live on 2026-11-26.
        CollectionStore Store;
        FakeLongPlaylist Ytm;
        Ytm.Install(Store);
        Store.SetLibraryLookup([&](const QString&, const QString&) { return std::optional<CollectionLoaded>{CollectionLoaded{Ytm.Header(), Many(100, "t"), {}}}; });
        CollectionPageModel Model;
        Model.SetStore(&Store);
        Model.SetKind(QStringLiteral("playlist"));
        Model.SetSourceId(QStringLiteral("PLlong"));
        QCOMPARE(Model.rowCount(), 100); // at once
        QVERIFY(!Model.IsComplete());
        QTRY_VERIFY(Model.IsLoadingAll());
        QTRY_VERIFY(Model.IsComplete());
        QCOMPARE(Model.rowCount(), 300);

        // Reopened later: the count matches and the list was fetched whole, so one request is enough.
        Store.SetRefreshIntervalMs(0);
        const int Continuations = Ytm.Continuations;
        CollectionPageModel Again;
        Again.SetStore(&Store);
        Again.SetKind(QStringLiteral("playlist"));
        Again.SetSourceId(QStringLiteral("PLlong"));
        QTRY_VERIFY(!Store.Find(CollectionStore::KeyOf("playlist", "PLlong"))->bRefreshing);
        QCOMPARE(Ytm.Continuations.load(), Continuations);
        QCOMPARE(Again.rowCount(), 300);
    }

    // ADR-0171: an open playlist page follows its library copy when that copy changes (an add
    // from another page, a refresh where the server disagreed), never an unchanged older one.
    void TheOpenPlaylistFollowsItsLibraryCopyWhenItChanges() {
        CollectionStore Store;
        const QString Key = Store.Put(QStringLiteral("playlist"), QStringLiteral("PL123"), OwnedHeader(), Playlist4());
        CollectionPageModel Model;
        Model.SetStore(&Store);
        Model.SetKind(QStringLiteral("playlist"));
        Model.SetSourceId(QStringLiteral("PL123"));
        QCOMPARE(Model.rowCount(), 4);
        const auto Library = [](std::vector<Track> Tracks, const int Count, const std::string& OtherTitle = "Other") {
            auto S = std::make_shared<LibrarySnapshot>();
            S->Playlists = {Playlist{.Id = "PL123", .Title = "Road Trip", .TrackCount = Count, .Tracks = std::move(Tracks)},
                            Playlist{.Id = "PLother", .Title = OtherTitle, .TrackCount = 1, .Tracks = {Song("zzzzzzzzzzz", "Z", "Z")}}};
            return S;
        };
        QVERIFY2(Store.FollowLibrary(Library(Playlist4(), 4)).isEmpty(), "the library agrees with the page");

        // Added from a track menu on another page; the refresh brought its entry id.
        std::vector<Track> Five = Playlist4();
        Five.push_back(Song("eeeeeeeeeee", "Added Elsewhere", "Someone", "S5"));
        QCOMPARE(Store.FollowLibrary(Library(Five, 5)), QStringList{Key});
        QCOMPARE(Model.rowCount(), 5);
        QCOMPARE(Model.GetHeader().value("trackCount").toInt(), 5);

        // Another playlist changed: this page is not rolled back to the library's copy.
        Store.Find(Key)->Tracks.pop_back(); // the page has seen something newer meanwhile
        Store.NotifyReset(Key);
        QVERIFY(Store.FollowLibrary(Library(Five, 5, "Renamed")).isEmpty());
        QCOMPARE(Model.rowCount(), 4);

        // A short copy (a sync that stopped early) is not taken either.
        std::vector<Track> Two = Playlist4();
        Two.resize(2);
        QVERIFY(Store.FollowLibrary(Library(Two, 40)).isEmpty());
        QCOMPARE(Model.rowCount(), 4);

        // The server disagreed with an optimistic edit: the page follows the server.
        std::vector<Track> Three = Playlist4();
        Three.erase(Three.begin() + 1);
        QCOMPARE(Store.FollowLibrary(Library(Three, 3)), QStringList{Key});
        QCOMPARE(Titles(Model), (QStringList{"Crazy in Love", "Umbrella", "Énergie"}));
        QCOMPARE(Model.GetHeader().value("trackCount").toInt(), 3);
    }

    void AFailedBatchKeepsWhatLoadedAndRetryResumes() {
        CollectionStore Store;
        FakeLongPlaylist Ytm;
        Ytm.FailAt = 1;
        Ytm.Install(Store);
        CollectionPageModel Model;
        Model.SetStore(&Store);
        Model.SetKind(QStringLiteral("playlist"));
        Model.SetSourceId(QStringLiteral("PLlong"));
        QTRY_VERIFY(!Model.GetLoadAllError().isEmpty());
        QCOMPARE(Model.rowCount(), 100);
        QVERIFY(!Model.IsLoadingAll());
        QVERIFY(Model.GetLoadAllError().contains(QStringLiteral("429")));
        Model.retryLoadAll();
        QTRY_VERIFY(Model.IsComplete());
        QCOMPARE(Model.rowCount(), 300);
        QVERIFY(Model.GetLoadAllError().isEmpty());
    }

    void AQueueStartedEarlyGrowsWithEveryLaterBatch() {
        CollectionStore Store;
        FakeLongPlaylist Ytm;
        Ytm.Install(Store);
        std::vector<std::string> Extended;
        bool bWrongContext = false;
        Store.SetQueueExtender([&](QueueContext::Kind Type, const std::string& Id, const std::vector<Track>& Tracks) {
            bWrongContext = bWrongContext || Type != QueueContext::Kind::Playlist || Id != "PLlong";
            for (const Track& T : Tracks) { Extended.push_back(T.VideoId); }
            return true;
        });
        CollectionPageModel Model;
        Model.SetStore(&Store);
        Model.SetKind(QStringLiteral("playlist"));
        Model.SetSourceId(QStringLiteral("PLlong"));
        QTRY_COMPARE(Model.rowCount(), 100);
        // What PlayFrom does once the engine has the first 100 tracks queued.
        Store.FollowQueue(CollectionStore::KeyOf("playlist", "PLlong"), QueueContext::Kind::Playlist, "PLlong", 100);
        QTRY_VERIFY(Model.IsComplete());
        QCOMPARE(Extended.size(), 200u);
        QVERIFY(!bWrongContext);
        QCOMPARE(Extended.front(), Many(1, "t", 100).front().VideoId);

        // Once the user plays something else the store stops following.
        CollectionPageModel Other;
        FakeLongPlaylist Ytm2;
        Ytm2.Prefix = "u";
        CollectionStore Store2;
        Ytm2.Install(Store2);
        int Calls = 0;
        Store2.SetQueueExtender([&](QueueContext::Kind, const std::string&, const std::vector<Track>&) { ++Calls; return false; });
        Other.SetStore(&Store2);
        Other.SetKind(QStringLiteral("playlist"));
        Other.SetSourceId(QStringLiteral("PLlong"));
        QTRY_COMPARE(Other.rowCount(), 100);
        Store2.FollowQueue(CollectionStore::KeyOf("playlist", "PLlong"), QueueContext::Kind::Playlist, "PLlong", 100);
        QTRY_VERIFY(Other.IsComplete());
        QCOMPARE(Calls, 1);
    }

    void ADownloadAskedForWhileLoadingCoversTheLaterBatches() {
        CollectionStore Store;
        FakeLongPlaylist Ytm;
        Ytm.Install(Store);
        CollectionPageModel Model;
        std::vector<std::string> Queued;
        Model.SetSignedInCheck([] { return true; });
        Model.SetDownloader({.Download = [&](const std::vector<std::string>& Ids) { Queued.insert(Queued.end(), Ids.begin(), Ids.end()); },
                             .IsDownloaded = [](const std::string&) { return false; }});
        Model.SetStore(&Store);
        Model.SetKind(QStringLiteral("playlist"));
        Model.SetSourceId(QStringLiteral("PLlong"));
        QTRY_COMPARE(Model.rowCount(), 100);
        QVERIFY(Model.IsLoadingAll());
        Model.download();
        QTRY_VERIFY(Model.IsComplete());
        QCOMPARE(Queued.size(), 300u);
        QCOMPARE(std::set<std::string>(Queued.begin(), Queued.end()).size(), 300u); // each once
    }

    void TheStoreEvictsIdleListsButNeverOneOnScreen() {
        CollectionStore Store;
        Store.SetLimits(2, 100'000);
        CollectionPageModel Shown;
        Shown.SetStore(&Store);
        Store.Put("playlist", "A", {{"playlistId", "A"}}, Playlist4());
        Shown.SetKind(QStringLiteral("playlist"));
        Shown.SetSourceId(QStringLiteral("A")); // retained from here on
        Store.Put("playlist", "B", {}, Playlist4());
        Store.Put("playlist", "C", {}, Playlist4());
        Store.Put("playlist", "D", {}, Playlist4());
        QVERIFY(Store.Find(CollectionStore::KeyOf("playlist", "A")) != nullptr);
        QVERIFY(Store.Size() <= 3u);
        QCOMPARE(Shown.rowCount(), 4);
    }

    void ArtistShelvesAreTaggedAndSubscribeRevertsOnFailure() {
        ArtistPageModel Model;
        Artist A;
        A.ChannelId = "UC1";
        A.Name = "Artist";
        A.MonthlyListenersText = "1M monthly audience";
        A.Shelves.push_back(Shelf{.Title = "Top songs", .MoreBrowseId = "VLOLAK5uy_x", .Tracks = {Song("aaaaaaaaaaa", "One", "Artist")}});
        A.Shelves.push_back(Shelf{.Title = "Singles", .MoreBrowseId = "MPADUC1", .MoreBrowseParams = "P", .Cards = {Card{.Kind = ItemKind::Single, .Title = "S"}}});
        A.Shelves.push_back(Shelf{.Title = "Fans might also like", .Cards = {Card{.Kind = ItemKind::Artist, .Title = "B"}}});
        A.Shelves.push_back(Shelf{.Title = "Empty"});
        Model.SetLoader([&](const QString&, std::function<void(Result<Artist>)> Done) { Done(A); });
        Model.SetChannelId(QStringLiteral("UC1"));
        QTRY_COMPARE(Model.rowCount(), 3); // the empty shelf is dropped
        QCOMPARE(Model.get(0).value("kind").toString(), QStringLiteral("songs"));
        QCOMPARE(Model.get(1).value("kind").toString(), QStringLiteral("cards"));
        QCOMPARE(Model.get(1).value("moreBrowseParams").toString(), QStringLiteral("P"));
        QCOMPARE(Model.get(2).value("kind").toString(), QStringLiteral("artists"));
        QCOMPARE(Model.GetHeader().value("monthlyListeners").toString(), QStringLiteral("1M monthly audience"));

        // Signed out: nothing is sent, the user is told why.
        bool bSent = false;
        Model.SetSignedInCheck([] { return false; });
        Model.SetSubscriber([&](const QString&, bool, std::function<void(Result<void>)>) { bSent = true; });
        QSignalSpy Toasts(&Model, &ArtistPageModel::toast);
        Model.setSubscribed(true);
        QVERIFY(!bSent);
        QCOMPARE(Toasts.count(), 1);

        // Signed in: optimistic, reverted on failure.
        Model.SetSignedInCheck([] { return true; });
        Model.SetSubscriber([&](const QString& Id, bool bOn, std::function<void(Result<void>)> Done) {
            QCOMPARE(Id, QStringLiteral("UC1"));
            QVERIFY(bOn);
            Done(MakeError(ErrorCode::HttpError, "nope"));
        });
        Model.setSubscribed(true);
        QVERIFY(Model.GetHeader().value("subscribed").toBool());
        QTRY_VERIFY(!Model.GetHeader().value("subscribed").toBool());
        QCOMPARE(Toasts.count(), 2);
    }

    void ChartsLoadOnceWithTheCountryAndValidateCodes() {
        ChartsPageModel Model;
        QStringList Asked;
        Model.SetChartsFetcher([&](const QString& Country, std::function<void(Result<ShelfPage>)> Done) {
            Asked << Country;
            ShelfPage Page;
            Page.Shelves.push_back(Shelf{.Title = "Top songs " + S(Country), .Tracks = {Song("aaaaaaaaaaa", "One", "A")}});
            Page.Countries = {{"Global", "ZZ"}, {"United States", "US"}};
            Page.Country = Country.isEmpty() ? "ZZ" : S(Country);
            Done(std::move(Page));
        });
        Model.SetCountry(QStringLiteral("us")); // before componentComplete: no fetch yet
        QVERIFY(Asked.isEmpty());
        Model.componentComplete();
        QTRY_COMPARE(Model.rowCount(), 1);
        QCOMPARE(Asked, QStringList{"US"});
        QTRY_COMPARE(Model.GetCountries().size(), 2);
        QCOMPARE(Model.GetCountryName(), QStringLiteral("United States"));

        Model.SetCountry(QStringLiteral("x1"));   // refused
        Model.SetCountry(QStringLiteral("ÜS"));   // refused (ASCII only)
        Model.SetCountry(QStringLiteral("ZZ"));
        QTRY_COMPARE(Model.get(0).value("title").toString(), QStringLiteral("Top songs ZZ"));
        QCOMPARE(Asked, (QStringList{"US", "ZZ"}));
        QCOMPARE(Model.GetCountryName(), QStringLiteral("Global"));
    }

    void ShelfMapsCarryTheirSeeAllParams() {
        const QVariantMap V = Convert::ToVariant(Shelf{.Title = "Albums", .MoreBrowseId = "MPADUC1", .MoreBrowseParams = "ggMI"});
        QCOMPARE(V.value("moreBrowseParams").toString(), QStringLiteral("ggMI"));
    }
};

QTEST_MAIN(PageModelTests)
#include "PageModelTests.moc"
