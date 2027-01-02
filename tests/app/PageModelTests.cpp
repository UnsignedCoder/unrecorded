#include <atomic>
#include <chrono>
#include <memory>
#include <set>
#include <thread>
#include <vector>

#include <QAbstractItemModelTester>
#include <QDateTime>
#include <QElapsedTimer>
#include <QSignalSpy>
#include <QtTest>

#include "app/Public/Bridge/BridgeSupport.h"
#include "app/Public/Models/ArtistPageModel.h"
#include "app/Public/Models/CollectionPageModel.h"
#include "app/Public/Models/MapListModel.h"
#include "engine/Public/Api/Events.h"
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
    /** MapListModel (ADR-0305): the phone pages' stand-ins and the Downloads list edit rows in place. */
    void MapListModelEditsRowsInPlace() {
        MapListModel Model;
        QAbstractItemModelTester Tester(&Model, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QSignalSpy Counts(&Model, &VariantListModel::countChanged);
        Model.setRows({QVariantMap{{"videoId", "a"}, {"title", "A"}}, QVariantMap{{"videoId", "b"}, {"title", "B"}},
                       QVariantMap{{"videoId", "c"}, {"title", "C"}}});
        QCOMPARE(Model.rowCount(), 3);
        const int TitleRole = Model.roleNames().key("title");
        QVERIFY(TitleRole >= 0);
        auto Titles = [&] {
            QStringList Out;
            for (int I = 0; I < Model.rowCount(); ++I) {
                Out << Model.data(Model.index(I), TitleRole).toString();
            }
            return Out;
        };

        QVERIFY(Model.moveRow(0, 2));
        QCOMPARE(Titles(), (QStringList{"B", "C", "A"}));
        QVERIFY(Model.moveRow(2, 0));
        QCOMPARE(Titles(), (QStringList{"A", "B", "C"}));
        QVERIFY(!Model.moveRow(0, 3));
        QVERIFY(!Model.moveRow(-1, 0));

        QVERIFY(Model.removeRowAt(1));
        QCOMPARE(Titles(), (QStringList{"A", "C"}));
        QVERIFY(!Model.removeRowAt(5));
        Model.insertRow(1, {{"videoId", "b"}, {"title", "B"}});
        Model.insertRow(99, {{"videoId", "d"}, {"title", "D"}}); // clamped to the end
        QCOMPARE(Titles(), (QStringList{"A", "B", "C", "D"}));

        QSignalSpy Changed(&Model, &QAbstractItemModel::dataChanged);
        QVERIFY(Model.replaceRow(0, {{"videoId", "a"}, {"title", "A2"}}));
        QCOMPARE(Changed.count(), 1);
        QCOMPARE(Model.get(0).value("title").toString(), QStringLiteral("A2"));
        QVERIFY(!Model.replaceRow(4, {}));
        QVERIFY(Counts.count() >= 3); // the remove and the two inserts (and the reset)
    }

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

    // ADR-0212: a drag-reorder is optimistic and a move on the diff path; a failed edit moves the
    // track back as a move too (no reload, no reset), and says why.
    void AFailedMoveSlidesBackWithoutAReload() {
        CollectionStore Store;
        CollectionPageModel Model;
        Model.SetStore(&Store);
        Model.SetSignedInCheck([] { return true; });
        int Loads = 0;
        Store.SetLoader([&](const QString&, const QString&, std::function<void(Result<CollectionLoaded>)> Done) {
            ++Loads;
            Done(CollectionLoaded{OwnedHeader(), Playlist4(), {}});
        });
        std::function<void(Result<void>)> Pending;
        std::vector<PlaylistEdit> Sent;
        Model.SetMutator([&](const QString&, std::vector<PlaylistEdit> Edits, std::function<void(Result<void>)> Done) {
            Sent.push_back(Edits.at(0));
            Pending = std::move(Done);
        });
        Store.Put("playlist", "PL123", OwnedHeader(), Playlist4());
        Model.SetKind(QStringLiteral("playlist"));
        Model.SetSourceId(QStringLiteral("PL123"));
        QAbstractItemModelTester Tester(&Model, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QSignalSpy Resets(&Model, &QAbstractItemModel::modelReset);
        QSignalSpy Moved(&Model, &QAbstractItemModel::rowsMoved);
        QSignalSpy Toasts(&Model, &CollectionPageModel::toast);
        const int LoadsBefore = Loads;

        Model.move(0, 2); // the drop
        QCOMPARE(Titles(Model), (QStringList{"Halo", "Umbrella", "Crazy in Love", "Énergie"}));
        QCOMPARE(Moved.count(), 1);
        QCOMPARE(Model.GetPendingEdits(), 1);
        QCOMPARE(Sent.at(0).Action, PlaylistEdit::Kind::MoveBefore);
        QCOMPARE(Sent.at(0).SetVideoId, std::string("S1"));
        QCOMPARE(Sent.at(0).BeforeSetVideoId, std::string("S4")); // Crazy in Love before Énergie
        std::thread([Done = Pending] { Done(MakeError(ErrorCode::HttpError, "409")); }).detach(); // a worker, like the engine
        QTRY_COMPARE(Toasts.count(), 1);
        QVERIFY(Toasts.at(0).at(0).toString().contains(QStringLiteral("409")));
        QCOMPARE(Titles(Model), (QStringList{"Crazy in Love", "Halo", "Umbrella", "Énergie"})); // back where it was
        QCOMPARE(Moved.count(), 2);   // and back as a move
        QCOMPARE(Resets.count(), 0);  // never a rebuild
        QCOMPARE(Loads, LoadsBefore); // nor a request
        QCOMPARE(Model.GetPendingEdits(), 0);

        // A success leaves the order alone.
        Model.move(3, 0);
        QCOMPARE(Titles(Model).first(), QStringLiteral("Énergie"));
        Pending({});
        QCoreApplication::processEvents();
        QCOMPARE(Titles(Model).first(), QStringLiteral("Énergie"));
        QCOMPARE(Model.GetPendingEdits(), 0);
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
        Model.SetDownloader({.Download = [&](const std::vector<DownloadTrack>& Tracks) {
                                 Queued.clear();
                                 for (const DownloadTrack& T : Tracks) {
                                     Queued.push_back(T.VideoId);
                                     QVERIFY(!T.Title.empty()); // the downloads list shows it offline
                                 }
                             },
                             .Remove = [&](const std::vector<std::string>& Ids, std::function<void(Result<void>)> Done) {
                                 for (const auto& Id : Ids) { Pinned.erase(Id); }
                                 Done({});
                             },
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

    // Review batch 4: the page refreshed on the next event-loop turn after asking for the removal,
    // which could come before the engine worker had unpinned anything; now it waits for Done.
    void RemoveDownloadRefreshesWhenTheRemovalHasLanded() {
        CollectionPageModel Model;
        std::set<std::string> Pinned{"aaaaaaaaaaa", "bbbbbbbbbbb"};
        std::function<void(Result<void>)> PendingDone;
        Model.SetSignedInCheck([] { return true; });
        Model.SetDownloader({.Download = [](const std::vector<DownloadTrack>&) {},
                             .Remove = [&](const std::vector<std::string>&, std::function<void(Result<void>)> Done) { PendingDone = std::move(Done); },
                             .IsDownloaded = [&](const std::string& Id) { return Pinned.contains(Id); },
                             .IsPending = [](const std::string&) { return false; }});
        Model.Show(OwnedHeader(), Playlist4());
        QCOMPARE(Model.GetDownloadedCount(), 2);
        QSignalSpy Toasts(&Model, &CollectionPageModel::toast);

        Model.removeDownload();
        QVERIFY(PendingDone);
        QCoreApplication::processEvents();
        QCOMPARE(Model.GetDownloadedCount(), 2); // nothing removed yet
        std::thread Worker([&] {
            Pinned.clear();
            PendingDone({});
        });
        Worker.join();
        QTRY_COMPARE(Model.GetDownloadedCount(), 0);
        QCOMPARE(Toasts.count(), 0);

        Model.removeDownload();
        PendingDone(MakeError(ErrorCode::IoError, "disk full"));
        QTRY_COMPARE(Toasts.count(), 1);
    }

    void DownloadSignedOutOnlyExplains() {
        CollectionPageModel Model;
        bool bCalled = false;
        Model.SetSignedInCheck([] { return false; });
        Model.SetDownloader({.Download = [&](const std::vector<DownloadTrack>&) { bCalled = true; }});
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
        QSignalSpy Resets(&Model, &QAbstractItemModel::modelReset);
        QTRY_COMPARE(Model.rowCount(), 300); // swapped in whole once the refresh had every batch
        // The stale list never grew mid-refresh (three batches would be three inserts): the swap
        // lands at once, as a diff the view animates (ADR-0180), not as a reset.
        QVERIFY(Inserts.count() <= 1);
        QCOMPARE(Resets.count(), 0);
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
        Model.SetDownloader({.Download = [&](const std::vector<DownloadTrack>& Tracks) { for (const DownloadTrack& T : Tracks) { Queued.push_back(T.VideoId); } },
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

    // ADR-0211: an album kept on disk by an earlier session opens complete, at once, with no
    // request while fresh; a stale copy is refreshed once and the change lands as a diff.
    void AnAlbumOpensFromDiskAndRefreshesOnlyWhenStale() {
        const auto Opened = [](const std::int64_t AgeMs, int& Loads, std::vector<Track> Fresh) {
            auto Store = std::make_unique<CollectionStore>();
            Store->SetLibraryLookup([AgeMs](const QString& Kind, const QString& Id) -> std::optional<CollectionLoaded> {
                if (Kind != QStringLiteral("album") || Id != QStringLiteral("MPREb_disk")) {
                    return std::nullopt;
                }
                Album A;
                A.Title = "From disk";
                A.ThumbnailUrl = "https://lh3.googleusercontent.com/art=w544-h544-l90-rj";
                A.Tracks = Playlist4();
                CollectionLoaded Out{CollectionStore::AlbumHeader(A), A.Tracks, {}};
                Out.Origin = QStringLiteral("disk");
                Out.FetchedAtMs = QDateTime::currentMSecsSinceEpoch() - AgeMs;
                return Out;
            });
            Store->SetLoader([&Loads, Fresh](const QString&, const QString&, std::function<void(Result<CollectionLoaded>)> Done) {
                ++Loads;
                Album A;
                A.Title = "From disk";
                A.Tracks = Fresh;
                Done(CollectionLoaded{CollectionStore::AlbumHeader(A), Fresh, {}});
            });
            return Store;
        };
        int FreshLoads = 0;
        auto FreshStore = Opened(30'000, FreshLoads, Playlist4());
        CollectionPageModel Fresh;
        Fresh.SetStore(FreshStore.get());
        Fresh.SetKind(QStringLiteral("album"));
        Fresh.SetSourceId(QStringLiteral("MPREb_disk"));
        QCOMPARE(Fresh.rowCount(), 4); // in the same call: no skeleton
        QVERIFY(!Fresh.IsLoading());
        QCOMPARE(Fresh.GetHeader().value("title").toString(), QStringLiteral("From disk"));
        QCoreApplication::processEvents();
        QCOMPARE(FreshLoads, 0); // younger than three minutes: nothing asked

        int StaleLoads = 0;
        std::vector<Track> Changed = Playlist4();
        Changed.push_back(Song("eeeeeeeeeee", "Bonus", "X", ""));
        auto StaleStore = Opened(10 * 60'000, StaleLoads, Changed);
        CollectionPageModel Stale;
        Stale.SetStore(StaleStore.get());
        QSignalSpy Resets(&Stale, &QAbstractItemModel::modelReset);
        QSignalSpy Inserted(&Stale, &QAbstractItemModel::rowsInserted);
        Stale.SetKind(QStringLiteral("album"));
        Stale.SetSourceId(QStringLiteral("MPREb_disk"));
        QCOMPARE(Stale.rowCount(), 4);
        const int ResetsAfterOpen = Resets.count();
        QTRY_COMPARE(Stale.rowCount(), 5);
        QCOMPARE(StaleLoads, 1); // one request
        QCOMPARE(Resets.count(), ResetsAfterOpen); // the new track was inserted, not the list rebuilt
        QVERIFY(Inserted.count() >= 1);
    }

    // ADR-0211: an artist from the engine's disk copy shows at once (no skeleton), then a stale
    // copy is refreshed in the background and its shelves move instead of resetting.
    void AnArtistOpensFromDiskAndRefreshesAsADiff() {
        Artist Disk;
        Disk.ChannelId = "UCdisk_artist";
        Disk.Name = "Disk artist";
        Disk.Shelves.push_back(Shelf{.Title = "Albums", .Cards = {Card{.Kind = ItemKind::Album, .Title = "One", .BrowseId = "MPREb_1"}}});
        Disk.Shelves.push_back(Shelf{.Title = "Singles", .Cards = {Card{.Kind = ItemKind::Single, .Title = "Two", .BrowseId = "MPREb_2"}}});
        Artist Network = Disk;
        std::swap(Network.Shelves[0], Network.Shelves[1]);
        int Loads = 0;
        ArtistPageModel Model;
        Model.SetCachedLookup([&](const QString& Id) -> std::optional<CachedArtist> {
            if (Id != QStringLiteral("UCdisk_artist")) {
                return std::nullopt;
            }
            return CachedArtist{Disk, QDateTime::currentMSecsSinceEpoch() - 10 * 60'000};
        });
        Model.SetLoader([&](const QString&, std::function<void(Result<Artist>)> Done) {
            ++Loads;
            Done(Network);
        });
        QSignalSpy LoadingChanged(&Model, &ArtistPageModel::loadingChanged);
        QSignalSpy Resets(&Model, &QAbstractItemModel::modelReset);
        QSignalSpy Moved(&Model, &QAbstractItemModel::rowsMoved);
        Model.SetChannelId(QStringLiteral("UCdisk_artist"));
        QCOMPARE(Model.rowCount(), 2);
        QCOMPARE(Model.GetHeader().value("name").toString(), QStringLiteral("Disk artist"));
        QCOMPARE(Model.GetOrigin(), QStringLiteral("disk"));
        QVERIFY(!Model.IsLoading()); // never a skeleton
        const int ResetsAfterOpen = Resets.count();
        QTRY_COMPARE(Model.GetOrigin(), QStringLiteral("network"));
        QCOMPARE(Loads, 1);
        QCOMPARE(Model.get(0).value("title").toString(), QStringLiteral("Singles"));
        QCOMPARE(Resets.count(), ResetsAfterOpen);
        QCOMPARE(Moved.count(), 1);
        QVERIFY(!Model.IsLoading());

        // A fresh disk copy asks nothing.
        int FreshLoads = 0;
        ArtistPageModel FreshModel;
        FreshModel.SetCachedLookup([&](const QString&) -> std::optional<CachedArtist> {
            Artist Copy = Disk;
            Copy.ChannelId = "UCdisk_fresh";
            return CachedArtist{Copy, QDateTime::currentMSecsSinceEpoch() - 1000};
        });
        FreshModel.SetLoader([&](const QString&, std::function<void(Result<Artist>)> Done) {
            ++FreshLoads;
            Done(Disk);
        });
        FreshModel.SetChannelId(QStringLiteral("UCdisk_fresh"));
        QCOMPARE(FreshModel.rowCount(), 2);
        QCoreApplication::processEvents();
        QCOMPARE(FreshLoads, 0);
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

    // --- Cached pages and animated refreshes (ADR-0180 to ADR-0182) ---

    static Card AlbumCard(const std::string& Id, const std::string& Title) {
        return Card{.Kind = ItemKind::Album, .Title = Title, .BrowseId = Id};
    }

    static ShelfPage HomeV1() {
        ShelfPage Page;
        Page.Title = "Home";
        Page.ContinuationToken = "tok-v1";
        Page.Shelves.push_back(Shelf{.Title = "Quick picks", .Tracks = {Song("aaaaaaaaaaa", "One", "A"), Song("bbbbbbbbbbb", "Two", "B")}});
        Page.Shelves.push_back(Shelf{.Title = "New releases", .MoreBrowseId = "FEmusic_new", .Cards = {AlbumCard("MPREb_1", "One"), AlbumCard("MPREb_2", "Two"), AlbumCard("MPREb_3", "Three")}});
        Page.Shelves.push_back(Shelf{.Title = "Mixed for you", .Cards = {AlbumCard("MPREb_9", "Mix")}});
        Page.Shelves.push_back(Shelf{.Title = "Gone tomorrow", .Cards = {AlbumCard("MPREb_8", "Old")}});
        return Page;
    }

    /** The same Home a few minutes later: shelves reordered, one gone, one new; cards inside a shelf moved, added and dropped. */
    static ShelfPage HomeV2() {
        ShelfPage Page;
        Page.Title = "Home";
        Page.ContinuationToken = "tok-v2";
        Page.Shelves.push_back(Shelf{.Title = "New releases", .MoreBrowseId = "FEmusic_new", .Cards = {AlbumCard("MPREb_3", "Three"), AlbumCard("MPREb_1", "One (Deluxe)"), AlbumCard("MPREb_4", "Four")}});
        Page.Shelves.push_back(Shelf{.Title = "Quick picks", .Tracks = {Song("aaaaaaaaaaa", "One", "A"), Song("bbbbbbbbbbb", "Two", "B")}});
        Page.Shelves.push_back(Shelf{.Title = "Brand new shelf", .Cards = {AlbumCard("MPREb_7", "Seven")}});
        Page.Shelves.push_back(Shelf{.Title = "Mixed for you", .Cards = {AlbumCard("MPREb_9", "Mix")}});
        return Page;
    }

    static QStringList ShelfTitles(const VariantListModel& Model) {
        QStringList Out;
        for (int I = 0; I < Model.rowCount(); ++I) {
            Out << Model.get(I).value("title").toString();
        }
        return Out;
    }

    static QStringList EntryTitles(QObject* Items) {
        QStringList Out;
        auto* Model = qobject_cast<VariantListModel*>(Items);
        for (int I = 0; Model && I < Model->rowCount(); ++I) {
            Out << Model->get(I).value("entry").toMap().value("title").toString();
        }
        return Out;
    }

    void AShelfPageOpensFromTheCacheAndRefreshesAsADiff() {
        ShelfPageModel::ClearMemory();
        const qint64 Now = 10'000'000;
        ShelfPageModel Model;
        int Requests = 0;
        std::function<void(Result<ShelfPageModel::Loaded>)> Pending;
        Model.SetClock([&] { return Now; });
        Model.SetCacheLookup([&](const QString& Id, const QString&) -> std::optional<CachedShelfPage> {
            if (Id != QStringLiteral("FEmusic_home")) {
                return std::nullopt;
            }
            return CachedShelfPage{HomeV1(), Now - 10 * 60 * 1000}; // ten minutes old: stale
        });
        Model.SetLoader([&](const QString&, const QString&, const QString&, bool, std::function<void(Result<ShelfPageModel::Loaded>)> Done) {
            ++Requests;
            Pending = std::move(Done);
        });
        Model.SetBrowseId(QStringLiteral("FEmusic_home"));
        // Shown in the same call, from the cache: no wait, no skeleton (count > 0), a quiet refresh.
        QCOMPARE(ShelfTitles(Model), (QStringList{"Quick picks", "New releases", "Mixed for you", "Gone tomorrow"}));
        QVERIFY(Model.IsFromCache());
        QVERIFY(Model.IsRefreshing());
        QVERIFY(!Model.IsReplacing());
        QCOMPARE(Requests, 1);
        // Model checks from here on (the tester calls fetchMore itself, which would have counted as a request above).
        QAbstractItemModelTester Tester(&Model, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QObject* NewReleases = Model.itemsAt(1);
        QObject* Mixed = Model.itemsAt(2);
        QVERIFY(NewReleases && Mixed);
        QCOMPARE(EntryTitles(NewReleases), (QStringList{"One", "Two", "Three"}));

        QSignalSpy Reset(&Model, &QAbstractItemModel::modelReset);
        QSignalSpy Moved(&Model, &QAbstractItemModel::rowsMoved);
        QSignalSpy Inserted(&Model, &QAbstractItemModel::rowsInserted);
        QSignalSpy Removed(&Model, &QAbstractItemModel::rowsRemoved);
        auto* Cards = qobject_cast<VariantListModel*>(NewReleases);
        QAbstractItemModelTester CardTester(Cards, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QSignalSpy CardReset(Cards, &QAbstractItemModel::modelReset);
        QSignalSpy CardInserted(Cards, &QAbstractItemModel::rowsInserted);
        QSignalSpy CardRemoved(Cards, &QAbstractItemModel::rowsRemoved);
        QSignalSpy CardMoved(Cards, &QAbstractItemModel::rowsMoved);
        QSignalSpy CardChanged(Cards, &QAbstractItemModel::dataChanged);
        Pending(ShelfPageModel::Loaded{HomeV2(), std::nullopt});
        QTRY_VERIFY(!Model.IsFromCache()); // the answer landed (the tester may then ask for more itself)
        QCOMPARE(ShelfTitles(Model), (QStringList{"New releases", "Quick picks", "Brand new shelf", "Mixed for you"}));
        QCOMPARE(Reset.count(), 0);    // never a reset of a page on screen
        QCOMPARE(Removed.count(), 1);  // "Gone tomorrow"
        QCOMPARE(Inserted.count(), 1); // "Brand new shelf"
        QCOMPARE(Moved.count(), 1);    // the two top shelves swapped: one move
        // Shelves that stayed kept their card models, which applied their own diff.
        QCOMPARE(Model.itemsAt(0), NewReleases);
        QCOMPARE(Model.itemsAt(3), Mixed);
        QCOMPARE(EntryTitles(NewReleases), (QStringList{"Three", "One (Deluxe)", "Four"}));
        QCOMPARE(CardReset.count(), 0);
        QCOMPARE(CardRemoved.count(), 1);
        QCOMPARE(CardInserted.count(), 1);
        QCOMPARE(CardMoved.count(), 1);
        QVERIFY(CardChanged.count() >= 1); // "One" became "One (Deluxe)" in place
        QVERIFY(!Model.IsFromCache());
    }

    void AFreshCacheIsShownWithoutAskingTheNetwork() {
        ShelfPageModel::ClearMemory();
        ShelfPageModel Model;
        int Requests = 0;
        Model.SetClock([] { return qint64{50'000'000}; });
        Model.SetCacheLookup([](const QString&, const QString&) { return std::optional<CachedShelfPage>(CachedShelfPage{HomeV1(), 50'000'000 - 60'000}); });
        Model.SetLoader([&](const QString&, const QString&, const QString&, bool, std::function<void(Result<ShelfPageModel::Loaded>)>) { ++Requests; });
        Model.SetBrowseId(QStringLiteral("FEmusic_home"));
        QCOMPARE(Model.rowCount(), 4);
        QCOMPARE(Requests, 0); // a minute old: younger than freshForMs, so no request (rule 6)
        QVERIFY(!Model.IsLoading());
        QVERIFY(Model.canFetchMore({})); // the cached continuation token still loads more
        Model.reload();                  // Retry / F5 always asks
        QCOMPARE(Requests, 1);
        QCOMPARE(Model.rowCount(), 4);   // and keeps the page on screen meanwhile
    }

    void APageNeverSeenShowsSkeletonsAndLoads() {
        ShelfPageModel::ClearMemory();
        ShelfPageModel Model;
        Model.SetCacheLookup([](const QString&, const QString&) { return std::optional<CachedShelfPage>(); });
        std::function<void(Result<ShelfPageModel::Loaded>)> Pending;
        Model.SetLoader([&](const QString&, const QString&, const QString&, bool, std::function<void(Result<ShelfPageModel::Loaded>)> Done) { Pending = std::move(Done); });
        Model.SetBrowseId(QStringLiteral("FEmusic_explore"));
        QVERIFY(Model.IsLoading());
        QCOMPARE(Model.rowCount(), 0); // the page shows its skeleton (loading && count === 0)
        QVERIFY(!Model.IsRefreshing());
        QSignalSpy Reset(&Model, &QAbstractItemModel::modelReset);
        Pending(ShelfPageModel::Loaded{HomeV1(), std::nullopt});
        QTRY_COMPARE(Model.rowCount(), 4);
        QCOMPARE(Reset.count(), 1); // the first fill is one reset (nothing to animate from)
    }

    void TheSessionCopyKeepsContinuationsAndTheScrollPosition() {
        ShelfPageModel::ClearMemory();
        qint64 Now = 70'000'000;
        const qint64 Saved = Now - 1000;
        const auto Lookup = [&](const QString&, const QString&) { return std::optional<CachedShelfPage>(CachedShelfPage{HomeV1(), Saved}); };
        int Requests = 0;
        const auto Loader = [&](const QString&, const QString&, const QString& Continuation, bool, std::function<void(Result<ShelfPageModel::Loaded>)> Done) {
            ++Requests;
            ShelfPage Page = Continuation.isEmpty() ? HomeV1() : ShelfPage{};
            if (!Continuation.isEmpty()) {
                Page.Shelves.push_back(Shelf{.Title = "From a continuation", .Cards = {AlbumCard("MPREb_50", "Later")}});
            }
            Done(ShelfPageModel::Loaded{std::move(Page), std::nullopt});
        };
        {
            ShelfPageModel First;
            First.SetClock([&] { return Now; });
            First.SetCacheLookup(Lookup);
            First.SetLoader(Loader);
            First.SetBrowseId(QStringLiteral("FEmusic_home"));
            QCOMPARE(First.rowCount(), 4);
            First.fetchMore({});
            QTRY_COMPARE(First.rowCount(), 5);
            First.saveScroll(640);
        } // the page is left (the router destroys it)
        QCOMPARE(Requests, 1);
        ShelfPageModel Back;
        Back.SetClock([&] { return Now; });
        Back.SetCacheLookup(Lookup);
        Back.SetLoader(Loader);
        Back.SetBrowseId(QStringLiteral("FEmusic_home"));
        QCOMPARE(Back.rowCount(), 5); // every shelf that was loaded, continuation included
        QCOMPARE(Back.GetSavedScroll(), qreal(640));
        QCOMPARE(Requests, 1);        // fresh: nothing asked

        // Another identity's (or no) cached page invalidates this session's copy.
        ShelfPageModel Other;
        Other.SetClock([&] { return Now; });
        Other.SetCacheLookup([&](const QString&, const QString&) { return std::optional<CachedShelfPage>(CachedShelfPage{HomeV2(), Now - 500}); });
        Other.SetLoader(Loader);
        Other.SetBrowseId(QStringLiteral("FEmusic_home"));
        QCOMPARE(ShelfTitles(Other), (QStringList{"New releases", "Quick picks", "Brand new shelf", "Mixed for you"}));
        QCOMPARE(Other.GetSavedScroll(), qreal(0));
    }

    // ADR-0188: YouTube signs i.ytimg.com thumbnails per fetch; the path names the picture.
    void SameArtworkIgnoresOnlyTheSignatureOfYtimgUrls() {
        const QString A = "https://i.ytimg.com/pl_c/PLx/studio_square_thumbnail.jpg?sqp=CJulotgG-1&rs=AMzJL3a";
        const QString B = "https://i.ytimg.com/pl_c/PLx/studio_square_thumbnail.jpg?sqp=CKuxotgG-2&rs=AMzJL3b";
        QVERIFY(ShelfPageModel::SameArtwork(A, A));
        QVERIFY(ShelfPageModel::SameArtwork(A, B));
        QVERIFY(!ShelfPageModel::SameArtwork(A, "https://i.ytimg.com/pl_c/PLy/studio_square_thumbnail.jpg?sqp=CJulotgG-1&rs=AMzJL3a"));
        QVERIFY(!ShelfPageModel::SameArtwork(A, "https://i9.ytimg.com/pl_c/PLx/studio_square_thumbnail.jpg?sqp=x"));     // another host
        QVERIFY(!ShelfPageModel::SameArtwork("https://music.youtube.com/image/mixart?r=AAA", "https://music.youtube.com/image/mixart?r=BBB")); // the query is the picture
        QVERIFY(!ShelfPageModel::SameArtwork("https://lh3.googleusercontent.com/a=w226", "https://lh3.googleusercontent.com/b=w226"));
        QVERIFY(!ShelfPageModel::SameArtwork("https://evil.example/ytimg.com/x.jpg?a", "https://evil.example/ytimg.com/x.jpg?b"));
        // ADR-0213: Google's image hosts carry the size in the path's "=" options, rewritten per request.
        QVERIFY(ShelfPageModel::SameArtwork("https://lh3.googleusercontent.com/a=w60-h60-l90-rj", "https://lh3.googleusercontent.com/a=w544-h544-l90-rj"));
        QVERIFY(ShelfPageModel::SameArtwork("https://yt3.ggpht.com/f=s88-c-k-c0x00ffffff-no-rj", "https://yt3.ggpht.com/f=s176-c-k-c0x00ffffff-no-rj"));
        QVERIFY(!ShelfPageModel::SameArtwork("https://lh3.googleusercontent.com/a=w60-h60-p", "https://lh3.googleusercontent.com/a=w60-h60-c"));
    }

    // ADR-0213: a playlist refresh with re-signed artwork keeps the header cover and the songs'
    // pictures shown, so nothing reloads; a real change still lands.
    void APlaylistRefreshKeepsTheShownArtwork() {
        const auto Signed = [](const std::string& Path, const std::string& Sig) { return "https://i.ytimg.com/" + Path + "?sqp=" + Sig; };
        const auto WithArt = [&](const std::string& Sig, const int Count) {
            std::vector<Track> Out = Playlist4();
            Out.resize(static_cast<std::size_t>(Count), Song("eeeeeeeeeee", "Bonus", "X", "S5"));
            for (Track& T : Out) {
                T.ThumbnailUrl = Signed("vi/" + T.VideoId + "/hq.jpg", Sig);
            }
            return Out;
        };
        QVariantMap Header = OwnedHeader();
        Header.insert("thumbnail", QString::fromStdString(Signed("pl_c/PL123/studio_square_thumbnail.jpg", "old")));
        Header.insert("trackCount", 4);
        CollectionStore Store;
        Store.SetRefreshIntervalMs(0);
        int Count = 4;
        std::string Sig = "new";
        Store.SetLoader([&](const QString&, const QString&, std::function<void(Result<CollectionLoaded>)> Done) {
            QVariantMap Fresh = Header;
            Fresh.insert("thumbnail", QString::fromStdString(Signed("pl_c/PL123/studio_square_thumbnail.jpg", Sig)));
            Fresh.insert("trackCount", Count);
            Done(CollectionLoaded{Fresh, WithArt(Sig, Count), {}});
        });
        Store.SetLibraryLookup([&](const QString&, const QString&) { return std::optional<CollectionLoaded>{CollectionLoaded{Header, WithArt("old", 4), {}}}; });
        CollectionPageModel Model;
        Model.SetStore(&Store);
        QSignalSpy Changed(&Model, &QAbstractItemModel::dataChanged);
        Model.SetKind(QStringLiteral("playlist"));
        Model.SetSourceId(QStringLiteral("PL123"));
        QTRY_VERIFY(Model.IsComplete() && !Store.Find(CollectionStore::KeyOf("playlist", "PL123"))->bRefreshing);
        QCOMPARE(Model.GetHeader().value("thumbnail").toString(), QString::fromStdString(Signed("pl_c/PL123/studio_square_thumbnail.jpg", "old")));
        // Only the `downloaded` re-read every reset/refresh asks for (one role); no row content changed.
        for (const QList<QVariant>& Args : Changed) {
            QCOMPARE(Args.at(2).value<QList<int>>().size(), 1);
        }

        // A real change (one more song, everything re-signed again): the known songs keep their pictures.
        Count = 5;
        Sig = "newer";
        Store.Open(QStringLiteral("playlist"), QStringLiteral("PL123"));
        QTRY_COMPARE(Model.rowCount(), 5);
        QCOMPARE(Model.get(0).value("thumbnail").toString(), QString::fromStdString(Signed("vi/" + Playlist4()[0].VideoId + "/hq.jpg", "old")));
        QCOMPARE(Model.get(4).value("thumbnail").toString(), QString::fromStdString(Signed("vi/eeeeeeeeeee/hq.jpg", "newer")));
        QCOMPARE(Model.GetHeader().value("thumbnail").toString(), QString::fromStdString(Signed("pl_c/PL123/studio_square_thumbnail.jpg", "old")));
    }

    // ADR-0213: an identical artist refresh (re-signed and re-sized artwork) emits nothing.
    void AnIdenticalArtistRefreshEmitsNothing() {
        const auto Make = [](const std::string& Size, const std::string& Sig) {
            Artist A;
            A.ChannelId = "UCsame_art";
            A.Name = "Same";
            A.ThumbnailUrl = "https://yt3.googleusercontent.com/face=" + Size + "-p-l90-rj";
            A.Shelves.push_back(Shelf{.Title = "Albums", .Cards = {Card{.Kind = ItemKind::Album, .Title = "One", .BrowseId = "MPREb_same",
                                                                         .ThumbnailUrl = "https://i.ytimg.com/vi/x/hq.jpg?sqp=" + Sig}}});
            return A;
        };
        ArtistPageModel Model;
        Model.SetCachedLookup([](const QString&) { return std::optional<CachedArtist>{}; });
        Artist Next = Make("w544-h544", "a");
        Model.SetLoader([&](const QString&, std::function<void(Result<Artist>)> Done) { Done(Next); });
        Model.SetChannelId(QStringLiteral("UCsame_art"));
        QTRY_COMPARE(Model.rowCount(), 1);
        const QString Face = Model.GetHeader().value("thumbnail").toString();
        QSignalSpy Changed(&Model, &QAbstractItemModel::dataChanged);
        QSignalSpy Header(&Model, &ArtistPageModel::headerChanged);
        Next = Make("w1200-h1200", "b");
        Model.reload();
        QTRY_COMPARE(Header.count(), 1);
        QCOMPARE(Model.GetHeader().value("thumbnail").toString(), Face);
        QCOMPARE(Changed.count(), 0);
        QVERIFY(Model.get(0).value("cards").toList().at(0).toMap().value("thumbnail").toString().endsWith(QStringLiteral("sqp=a")));
    }

    // ADR-0188: a background refresh that brings the same page changes nothing on screen, even
    // though every playlist thumbnail URL came back with a new signature.
    void AnIdenticalRefreshEmitsNothing() {
        ShelfPageModel::ClearMemory();
        const auto Home = [](const int Fetch) {
            ShelfPage Page = HomeV1();
            for (Shelf& Row : Page.Shelves) {
                for (Card& C : Row.Cards) {
                    C.ThumbnailUrl = "https://i.ytimg.com/pl_c/" + C.BrowseId + "/studio_square_thumbnail.jpg?sqp=CJulotgG-" + std::to_string(Fetch) + "&rs=s" + std::to_string(Fetch);
                }
                for (Track& T : Row.Tracks) {
                    T.ThumbnailUrl = "https://i.ytimg.com/vi/" + T.VideoId + "/sddefault.jpg?sqp=" + std::to_string(Fetch);
                }
            }
            return Page;
        };
        const qint64 Now = 20'000'000;
        ShelfPageModel Model;
        Model.SetClock([&] { return Now; });
        Model.SetCacheLookup([&](const QString&, const QString&) { return std::optional<CachedShelfPage>(CachedShelfPage{Home(1), Now - 10 * 60 * 1000}); });
        std::function<void(Result<ShelfPageModel::Loaded>)> Pending;
        Model.SetLoader([&](const QString&, const QString&, const QString&, bool, std::function<void(Result<ShelfPageModel::Loaded>)> Done) { Pending = std::move(Done); });
        Model.SetBrowseId(QStringLiteral("FEmusic_home"));
        QVERIFY(Pending);
        const QString ShownThumb = Model.get(1).value("cards").toList().front().toMap().value("thumbnail").toString();

        std::vector<std::unique_ptr<QSignalSpy>> Spies;
        const auto Watch = [&](QAbstractItemModel* M) {
            Spies.push_back(std::make_unique<QSignalSpy>(M, &QAbstractItemModel::modelReset));
            Spies.push_back(std::make_unique<QSignalSpy>(M, &QAbstractItemModel::rowsInserted));
            Spies.push_back(std::make_unique<QSignalSpy>(M, &QAbstractItemModel::rowsRemoved));
            Spies.push_back(std::make_unique<QSignalSpy>(M, &QAbstractItemModel::rowsMoved));
            Spies.push_back(std::make_unique<QSignalSpy>(M, &QAbstractItemModel::dataChanged));
        };
        Watch(&Model);
        for (int I = 0; I < Model.rowCount(); ++I) {
            Watch(qobject_cast<QAbstractItemModel*>(Model.itemsAt(I)));
        }
        Pending(ShelfPageModel::Loaded{Home(2), std::nullopt});
        QTRY_VERIFY(!Model.IsFromCache()); // the answer landed
        for (const auto& Spy : Spies) {
            QCOMPARE(Spy->count(), 0);
        }
        // The URL already shown stays (it is still valid and already in the caches).
        QCOMPARE(Model.get(1).value("cards").toList().front().toMap().value("thumbnail").toString(), ShownThumb);

        // A real new picture for the same card is taken: one dataChanged on that shelf and on its item.
        ShelfPage Changed = Home(3);
        Changed.Shelves[1].Cards[0].ThumbnailUrl = "https://lh3.googleusercontent.com/new=w226-h226";
        QSignalSpy ShelfChanged(&Model, &QAbstractItemModel::dataChanged);
        QSignalSpy ItemChanged(qobject_cast<QAbstractItemModel*>(Model.itemsAt(1)), &QAbstractItemModel::dataChanged);
        Model.reload();
        QVERIFY(Pending);
        Pending(ShelfPageModel::Loaded{Changed, std::nullopt});
        QTRY_COMPARE(ItemChanged.count(), 1);
        QCOMPARE(ShelfChanged.count(), 1);
        QCOMPARE(Model.get(1).value("cards").toList().front().toMap().value("thumbnail").toString(), QStringLiteral("https://lh3.googleusercontent.com/new=w226-h226"));
        QVERIFY(Model.get(1).value("cards").toList().at(1).toMap().value("thumbnail").toString().contains(QStringLiteral("-1&"))); // the others kept fetch 1's URL
    }

    void OpeningACachedHomeTakesAFewMilliseconds() {
        // A Home the size YTM sends signed in: 14 shelves, Quick picks with 20 songs, 15 cards in the others.
        ShelfPage Home;
        Home.Title = "Home";
        Home.ContinuationToken = "tok";
        Shelf Quick{.Title = "Quick picks"};
        for (int I = 0; I < 20; ++I) {
            Quick.Tracks.push_back(Song("q", "Song", "Artist"));
            Quick.Tracks.back().VideoId = "qqqqqqqq" + std::to_string(100 + I);
        }
        Home.Shelves.push_back(Quick);
        for (int S = 0; S < 13; ++S) {
            Shelf Row{.Title = "Shelf " + std::to_string(S), .MoreBrowseId = "VLPL" + std::to_string(S)};
            for (int C = 0; C < 15; ++C) {
                Row.Cards.push_back(Card{.Kind = ItemKind::Album, .Title = "Album " + std::to_string(C), .Subtitle = "Album • Artist • 2026",
                                         .BrowseId = "MPREb_" + std::to_string(S * 100 + C), .ThumbnailUrl = "https://lh3.googleusercontent.com/x=w226-h226",
                                         .Artists = {{"UC1", "Artist"}}});
            }
            Home.Shelves.push_back(Row);
        }
        const qint64 Now = 90'000'000;
        const auto Lookup = [&](const QString&, const QString&) { return std::optional<CachedShelfPage>(CachedShelfPage{Home, Now - 1000}); };
        ShelfPageModel::ClearMemory();
        QElapsedTimer Timer;
        double FromDiskMs = 0;
        double FromMemoryMs = 0;
        {
            ShelfPageModel Model;
            Model.SetClock([&] { return Now; });
            Model.SetCacheLookup(Lookup);
            Model.SetLoader([](const QString&, const QString&, const QString&, bool, std::function<void(Result<ShelfPageModel::Loaded>)>) {});
            Timer.start();
            Model.SetBrowseId(QStringLiteral("FEmusic_home"));
            FromDiskMs = static_cast<double>(Timer.nsecsElapsed()) / 1e6;
            QCOMPARE(Model.rowCount(), 14);
        }
        {
            ShelfPageModel Model;
            Model.SetClock([&] { return Now; });
            Model.SetCacheLookup(Lookup);
            Model.SetLoader([](const QString&, const QString&, const QString&, bool, std::function<void(Result<ShelfPageModel::Loaded>)>) {});
            Timer.start();
            Model.SetBrowseId(QStringLiteral("FEmusic_home"));
            FromMemoryMs = static_cast<double>(Timer.nsecsElapsed()) / 1e6;
            QCOMPARE(Model.rowCount(), 14);
        }
        // The refresh diff on screen: two shelves swapped, a card replaced in every shelf.
        ShelfPage Fresh = Home;
        std::swap(Fresh.Shelves[1], Fresh.Shelves[2]);
        for (Shelf& Row : Fresh.Shelves) {
            if (!Row.Cards.empty()) {
                Row.Cards[3].BrowseId += "_new";
            }
        }
        ShelfPageModel Model;
        Model.SetClock([&] { return Now; });
        Model.SetFreshForMs(0);
        Model.SetCacheLookup(Lookup);
        std::function<void(Result<ShelfPageModel::Loaded>)> Pending;
        Model.SetLoader([&](const QString&, const QString&, const QString&, bool, std::function<void(Result<ShelfPageModel::Loaded>)> Done) { Pending = std::move(Done); });
        Model.SetBrowseId(QStringLiteral("FEmusic_home"));
        QVERIFY(Pending);
        QSignalSpy Reset(&Model, &QAbstractItemModel::modelReset);
        Timer.start();
        Pending(ShelfPageModel::Loaded{Fresh, std::nullopt});
        while (Model.IsFromCache() && Timer.elapsed() < 5000) {
            QCoreApplication::processEvents(); // the answer is posted to the GUI thread, as from an engine worker
        }
        QVERIFY(!Model.IsFromCache());
        const double DiffMs = static_cast<double>(Timer.nsecsElapsed()) / 1e6;
        QCOMPARE(Reset.count(), 0);
        qInfo("[ cached Home ] 14 shelves / 215 items: open from the engine cache %.2f ms, from this session's copy %.2f ms, refresh diff %.2f ms",
              FromDiskMs, FromMemoryMs, DiffMs);
        QVERIFY2(FromDiskMs < 100 && FromMemoryMs < 100, "debug build budget");
    }

    void ACollectionRefreshMovesDuplicatesAndRemovalsWithoutAReset() {
        CollectionStore Store;
        CollectionPageModel Model;
        Model.SetStore(&Store);
        QAbstractItemModelTester Tester(&Model, QAbstractItemModelTester::FailureReportingMode::QtTest);
        // The same song twice (two playlist entries), as YTM allows.
        std::vector<Track> Before = {Song("aaaaaaaaaaa", "A", "X", "E1"), Song("bbbbbbbbbbb", "B", "X", "E2"), Song("aaaaaaaaaaa", "A", "X", "E3"),
                                     Song("ccccccccccc", "C", "X", "E4"), Song("ddddddddddd", "D", "X", "E5")};
        Store.Put("playlist", "PLdup", OwnedHeader(), Before);
        Model.SetKind(QStringLiteral("playlist"));
        Model.SetSourceId(QStringLiteral("PLdup"));
        QCOMPARE(Model.rowCount(), 5);
        QSignalSpy Reset(&Model, &QAbstractItemModel::modelReset);
        QSignalSpy Moved(&Model, &QAbstractItemModel::rowsMoved);
        QSignalSpy Inserted(&Model, &QAbstractItemModel::rowsInserted);
        QSignalSpy Removed(&Model, &QAbstractItemModel::rowsRemoved);
        QSignalSpy Changed(&Model, &QAbstractItemModel::dataChanged);
        // The refresh: the second copy of A is gone, D moved to the top, C renamed, E added.
        std::vector<Track> After = {Song("ddddddddddd", "D", "X", "E5"), Song("aaaaaaaaaaa", "A", "X", "E1"), Song("bbbbbbbbbbb", "B", "X", "E2"),
                                    Song("ccccccccccc", "C (Live)", "X", "E4"), Song("eeeeeeeeeee", "E", "X", "E6")};
        Store.Put("playlist", "PLdup", OwnedHeader(), After);
        QCOMPARE(Titles(Model), (QStringList{"D", "A", "B", "C (Live)", "E"}));
        QCOMPARE(Reset.count(), 0);
        QCOMPARE(Removed.count(), 1);
        QCOMPARE(Moved.count(), 1);
        QCOMPARE(Inserted.count(), 1);
        QVERIFY(Changed.count() >= 1);
        // A filter change is instant (one reset), not an animation of thousands of rows.
        Model.SetFilter(QStringLiteral("a"));
        QCOMPARE(Reset.count(), 1);
    }

    void AnOwnerRemovalAnimatesAsOneRemovedRow() {
        CollectionStore Store;
        CollectionPageModel Model;
        Model.SetStore(&Store);
        Model.SetSignedInCheck([] { return true; });
        Model.SetMutator([](const QString&, std::vector<PlaylistEdit>, std::function<void(Result<void>)> Done) { Done({}); });
        Store.Put("playlist", "PL123", OwnedHeader(), Playlist4());
        Model.SetKind(QStringLiteral("playlist"));
        Model.SetSourceId(QStringLiteral("PL123"));
        QSignalSpy Reset(&Model, &QAbstractItemModel::modelReset);
        QSignalSpy Removed(&Model, &QAbstractItemModel::rowsRemoved);
        Model.removeAt(1);
        QCOMPARE(Removed.count(), 1);
        QCOMPARE(Reset.count(), 0);
        QCOMPARE(Titles(Model), (QStringList{"Crazy in Love", "Umbrella", "Énergie"}));
    }

    void TheLibraryAppliesASyncAsADiff() {
        EventBus Bus;
        LibraryModel Model;
        Model.SubscribeTo(Bus);
        QAbstractItemModelTester Tester(&Model, QAbstractItemModelTester::FailureReportingMode::QtTest);
        LibrarySnapshot Library;
        Library.Playlists = {Playlist{.Id = "LM", .Title = "Liked"}, Playlist{.Id = "PL1", .Title = "One"}, Playlist{.Id = "PL2", .Title = "Two"}};
        Model.Show(Library);
        QCOMPARE(Model.rowCount(), 3);
        QSignalSpy Reset(&Model, &QAbstractItemModel::modelReset);
        QSignalSpy Inserted(&Model, &QAbstractItemModel::rowsInserted);
        QSignalSpy Removed(&Model, &QAbstractItemModel::rowsRemoved);
        LibrarySnapshot Synced;
        Synced.Playlists = {Playlist{.Id = "LM", .Title = "Liked"}, Playlist{.Id = "PL3", .Title = "Three"}, Playlist{.Id = "PL2", .Title = "Two"}};
        Bus.Publish(Events::LibraryUpdated{std::make_shared<const LibrarySnapshot>(Synced)});
        QTRY_COMPARE(Model.get(1).value("title").toString(), QStringLiteral("Three"));
        QCOMPARE(Reset.count(), 0);
        QCOMPARE(Inserted.count(), 1);
        QCOMPARE(Removed.count(), 1);
    }

    void ShelfMapsCarryTheirSeeAllParams() {
        const QVariantMap V = Convert::ToVariant(Shelf{.Title = "Albums", .MoreBrowseId = "MPADUC1", .MoreBrowseParams = "ggMI"});
        QCOMPARE(V.value("moreBrowseParams").toString(), QStringLiteral("ggMI"));
    }
};

QTEST_MAIN(PageModelTests)
#include "PageModelTests.moc"
