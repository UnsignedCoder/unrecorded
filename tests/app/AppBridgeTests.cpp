#include <QBuffer>

#include <thread>

#include "app/Public/Shell/UiStallWatchdog.h"
#include "engine/Public/Core/CrashReporter.h"
#include <atomic>
#include <future>
#include <windows.h>
#include <QDirIterator>
#include <QRegularExpression>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QTemporaryDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QtTest>
#include <QDesktopServices>
#include <QImageReader>
#include <QQmlEngine>

#include "app/Public/Bridge/ActionBridge.h"
#include "app/Public/Bridge/Artwork.h"
#include "app/Public/Bridge/EngineBridge.h"
#include "app/Public/Bridge/JamBridge.h"
#include "app/Public/Bridge/MigrationBridge.h"
#include "app/Public/Bridge/SettingsBridge.h"
#include "app/Public/Bridge/BridgeSupport.h"
#include "app/Public/Bridge/PlayerBridge.h"
#include "app/Public/Design/Theme.h"
#include "app/Public/Design/SkinManager.h"
#include "app/Public/Design/ThemeManager.h"
#include "app/Public/Design/DynamicColourTheme.h"
#include "app/Public/Platform/MobilePlatform.h"
#include "app/Public/Platform/SystemAccessibility.h"
#include "app/Public/Models/PageModels.h"
#include "app/Public/Models/SearchModels.h"
#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Library/SearchEngine.h"
#include "engine/Public/Library/LibraryCache.h"
#include "engine/Public/Library/LibraryEdits.h"
#include "app/Public/Models/RelatedModel.h"
#include "app/Public/Shell/ExternalUrlGuard.h"
#include "engine/Public/Core/Logger.h"
#include "engine/Public/Auth/AccountDirectory.h"
#include "engine/Public/Core/Settings.h"
#include "engine/Public/Library/LibraryCache.h"
#include "engine/Public/Queue/QueueModel.h"
#include "tests/common/FakeDownloadSource.h"
#include "tests/engine/Api/FakeAndroidHost.h"

using namespace unsignedhx;

namespace {
    Track MakeTrack(const char* Id, const char* Title) {
        return Track{.VideoId = Id, .Title = Title, .Artists = {{"UC1", "Ann"}, {"", "Bo"}}, .Album = {"MPREb_1", "Album"}, .DurationSeconds = 200,
                     .DurationLabel = "3:20", .ThumbnailUrl = "https://i.ytimg.com/x.jpg"};
    }

    int Role(const QAbstractItemModel& Model, const char* Name) {
        return Model.roleNames().key(Name, -1);
    }
} // namespace

/** Bridge and model tests: no QML engine, no network (loaders are injected), GUI-thread marshalling included. */
class AppBridgeTests : public QObject {
    Q_OBJECT

private slots:
    void TrackConversionRoundTrips() {
        const Track In = MakeTrack("dQw4w9WgXcQ", "Song");
        const QVariantMap V = Convert::ToVariant(In);
        QCOMPARE(V.value("artistsText").toString(), QStringLiteral("Ann, Bo"));
        QCOMPARE(V.value("like").toString(), QStringLiteral("none"));
        const Track Out = Convert::TrackFromVariant(V);
        QCOMPARE(Out.VideoId, In.VideoId);
        QCOMPARE(Out.Artists.size(), std::size_t{2});
        QCOMPARE(Out.Artists[0].Id, std::string("UC1"));
        QCOMPARE(Out.Album.Name, std::string("Album"));
        QCOMPARE(Out.DurationSeconds, 200);
        QVariantMap Joined = V; // a download row: the joined names only
        Joined.remove("artists");
        const Track FromDownload = Convert::TrackFromVariant(Joined);
        QCOMPARE(FromDownload.Artists.size(), std::size_t{1});
        QCOMPARE(FromDownload.Artists[0].Name, std::string("Ann, Bo"));
        QCOMPARE(Q("Beyoncé"), QStringLiteral("Beyoncé")); // UTF-8 both ways
        QCOMPARE(S(QStringLiteral("Beyoncé")), std::string("Beyoncé"));
    }

    void TrackListLoadsOnTheGuiThreadAndIgnoresStaleReplies() {
        TrackListModel Model;
        std::vector<std::function<void(Result<TrackListModel::Loaded>)>> Pending;
        Model.SetLoader([&](const QString&, const QString&, std::function<void(Result<TrackListModel::Loaded>)> Done) { Pending.push_back(std::move(Done)); });
        Model.SetKind(QStringLiteral("playlist"));
        Model.SetSourceId(QStringLiteral("PL1")); // load 1
        Model.SetSourceId(QStringLiteral("PL2")); // load 2 supersedes it
        QCOMPARE(Pending.size(), std::size_t{2});
        QVERIFY(Model.IsLoading());
        // Replies arrive from a worker thread, newest first then the stale one.
        std::thread Worker([&] {
            Pending[1](TrackListModel::Loaded{{{"title", "Two"}}, {MakeTrack("bbbbbbbbbbb", "B1"), MakeTrack("ccccccccccc", "B2")}});
            Pending[0](TrackListModel::Loaded{{{"title", "One (stale)"}}, {MakeTrack("aaaaaaaaaaa", "A")}});
        });
        Worker.join();
        QTRY_COMPARE(Model.rowCount(), 2);
        QTest::qWait(50); // let the stale reply be delivered too
        QCOMPARE(Model.GetHeader().value("title").toString(), QStringLiteral("Two"));
        QCOMPARE(Model.data(Model.index(1), Role(Model, "title")).toString(), QStringLiteral("B2"));
        QVERIFY(Model.data(Model.index(0), Role(Model, "playable")).toBool());
        QVERIFY(!Model.IsLoading());
    }

    void TrackListReportsErrors() {
        TrackListModel Model;
        Model.SetLoader([](const QString&, const QString&, std::function<void(Result<TrackListModel::Loaded>)> Done) {
            Done(MakeError(ErrorCode::NotFound, "playlist gone"));
        });
        Model.SetKind(QStringLiteral("liked"));
        QTRY_COMPARE(Model.GetError(), QStringLiteral("playlist gone"));
        QCOMPARE(Model.rowCount(), 0);
    }

    void ShelfPageFetchesMoreThroughContinuations() {
        ShelfPageModel Model;
        QStringList Calls;
        Model.SetLoader([&](const QString& Key, const QString&, const QString& Continuation, bool bSearch,
                            std::function<void(Result<ShelfPageModel::Loaded>)> Done) {
            Calls << (bSearch ? "search:" : "browse:") + Key + "|" + Continuation;
            ShelfPage Page;
            Page.Title = "Home";
            Page.Shelves.push_back(Shelf{.Title = Continuation.isEmpty() ? "Quick picks" : "More"});
            Page.ContinuationToken = Continuation.isEmpty() ? "tok1" : "";
            Page.Chips = {{"Relax", "p1"}};
            Done(ShelfPageModel::Loaded{std::move(Page), std::nullopt});
        });
        Model.SetBrowseId(QStringLiteral("FEmusic_home"));
        QTRY_COMPARE(Model.rowCount(), 1);
        QCOMPARE(Model.GetChips().size(), 1);
        QVERIFY(Model.canFetchMore({}));
        Model.fetchMore({});
        QTRY_COMPARE(Model.rowCount(), 2);
        QVERIFY(!Model.canFetchMore({})); // no more token
        QCOMPARE(Model.get(1).value("title").toString(), QStringLiteral("More"));
        Model.search(QStringLiteral("  daft punk "));
        QTRY_COMPARE(Calls.size(), 3);
        QCOMPARE(Calls.last(), QStringLiteral("search:daft punk|"));
    }

    void QueueModelFollowsQueueEvents() {
        QueueModel Queue;
        EventBus Bus;
        QueueListModel Model(&Queue, &Bus);
        QCOMPARE(Model.rowCount(), 0);
        Queue.SetQueue({MakeTrack("aaaaaaaaaaa", "A"), MakeTrack("bbbbbbbbbbb", "B"), MakeTrack("ccccccccccc", "C")}, 1, QueueContext{.Title = "Mix"});
        Bus.Publish(Events::QueueChanged{Queue.GetRevision()});
        QTRY_COMPARE(Model.rowCount(), 3);
        QCOMPARE(Model.GetCurrentIndex(), 1);
        QCOMPARE(Model.GetContextTitle(), QStringLiteral("Mix"));
        QVERIFY(Model.data(Model.index(1), Role(Model, "current")).toBool());
        Model.move(2, 0);
        QCOMPARE(Model.get(0).value("title").toString(), QStringLiteral("C"));
        Model.setRepeat(QStringLiteral("one"));
        QCOMPARE(Model.GetRepeat(), QStringLiteral("one"));
        Model.addToQueue({Convert::ToVariant(MakeTrack("ddddddddddd", "D"))});
        QCOMPARE(Model.rowCount(), 4);
        QVERIFY(Model.get(3).value("userAdded").toBool());
    }

    // "Why does problem 1 freeze the app?": every track change reset the whole queue model.
    void QueueModelTrackChangesTouchOnlyTwoRows() {
        QueueModel Queue;
        EventBus Bus;
        std::vector<Track> Many;
        for (int I = 0; I < 500; ++I) {
            Many.push_back(MakeTrack(QStringLiteral("v%1").arg(I, 10, 10, QLatin1Char('0')).toUtf8().constData(), "T"));
        }
        Queue.SetQueue(Many, 0, {});
        QueueListModel Model(&Queue, &Bus);
        QCOMPARE(Model.rowCount(), 500);
        QSignalSpy Reset(&Model, &QAbstractItemModel::modelReset);
        QSignalSpy Changed(&Model, &QAbstractItemModel::dataChanged);
        (void)Queue.Next();
        Bus.Publish(Events::QueueChanged{Queue.GetRevision()});
        QTRY_COMPARE(Model.GetCurrentIndex(), 1);
        QCOMPARE(Reset.count(), 0);
        QCOMPARE(Changed.count(), 2); // old current off, new current on
        QVERIFY(!Model.data(Model.index(0), Role(Model, "current")).toBool());
        QVERIFY(Model.data(Model.index(1), Role(Model, "current")).toBool());
        // ADR-0153: an edit is applied as the rows that changed (the view animates them), not a reset.
        QSignalSpy Removed(&Model, &QAbstractItemModel::rowsRemoved);
        QSignalSpy Moved(&Model, &QAbstractItemModel::rowsMoved);
        QSignalSpy Inserted(&Model, &QAbstractItemModel::rowsInserted);
        Model.remove(10);
        QCOMPARE(Reset.count(), 0);
        QCOMPARE(Removed.count(), 1);
        QCOMPARE(Model.rowCount(), 499);
        const QString Fifth = Model.get(5).value("itemId").toString();
        Model.move(5, 2); // a drag in the queue drawer, or Ctrl+Up
        QCOMPARE(Reset.count(), 0);
        QCOMPARE(Moved.count(), 1);
        QCOMPARE(Model.get(2).value("itemId").toString(), Fifth);
        Model.move(2, 20); // downwards too
        QCOMPARE(Moved.count(), 2);
        QCOMPARE(Model.get(20).value("itemId").toString(), Fifth);
        Model.addToQueue({Convert::ToVariant(MakeTrack("zzzzzzzzzzz", "Z"))});
        QCOMPARE(Inserted.count(), 1);
        QCOMPARE(Model.rowCount(), 500);
        QCOMPARE(Reset.count(), 0);
    }

    // ADR-0153: VariantListModel::ApplyRows turns a new row list into removes, moves and inserts.
    void ApplyRowsProducesTheSmallestChange() {
        const auto Rows = [](const QStringList& Ids) {
            QList<QVariantMap> Out;
            for (const QString& Id : Ids) {
                Out.push_back({{"itemId", Id}, {"title", Id.toUpper()}});
            }
            return Out;
        };
        const auto Ids = [](const VariantListModel& M) {
            QStringList Out;
            for (int I = 0; I < M.rowCount(); ++I) {
                Out << M.get(I).value("itemId").toString();
            }
            return Out;
        };
        VariantListModel M({"itemId", "title"});
        M.SetRows(Rows({"a", "b", "c", "d", "e"}));
        QSignalSpy Reset(&M, &QAbstractItemModel::modelReset);
        QSignalSpy Moved(&M, &QAbstractItemModel::rowsMoved);
        QSignalSpy Removed(&M, &QAbstractItemModel::rowsRemoved);
        QSignalSpy Inserted(&M, &QAbstractItemModel::rowsInserted);
        QSignalSpy Changed(&M, &QAbstractItemModel::dataChanged);
        QVERIFY(M.ApplyRows(Rows({"a", "d", "b", "c", "e"}), "itemId"));
        QCOMPARE(Ids(M), QStringList({"a", "d", "b", "c", "e"}));
        QCOMPARE(Moved.count(), 1);
        QVERIFY(M.ApplyRows(Rows({"d", "b", "c", "a", "e"}), "itemId")); // a slides down past d, b, c: one move
        QCOMPARE(Ids(M), QStringList({"d", "b", "c", "a", "e"}));
        QCOMPARE(Moved.count(), 2);
        QVERIFY(M.ApplyRows(Rows({"a", "b", "e"}), "itemId")); // d and c gone (two separate runs), a back up
        QCOMPARE(Ids(M), QStringList({"a", "b", "e"}));
        QCOMPARE(Removed.count(), 2);
        QCOMPARE(Moved.count(), 3);
        QVERIFY(M.ApplyRows(Rows({"x", "a", "b", "y", "e"}), "itemId"));
        QCOMPARE(Ids(M), QStringList({"x", "a", "b", "y", "e"}));
        QCOMPARE(Inserted.count(), 2);
        QList<QVariantMap> Renamed = Rows({"x", "a", "b", "y", "e"});
        Renamed[2].insert("title", "Bee");
        QVERIFY(M.ApplyRows(Renamed, "itemId"));
        QCOMPARE(Changed.count(), 1);
        QCOMPARE(M.get(2).value("title").toString(), QStringLiteral("Bee"));
        QCOMPARE(Reset.count(), 0);
        // Duplicate or missing ids, or a big reshuffle, reset instead.
        QVERIFY(!M.ApplyRows(Rows({"a", "a"}), "itemId"));
        QCOMPARE(Reset.count(), 1);
        QStringList Many, Reversed;
        for (int I = 0; I < 100; ++I) {
            Many << QString::number(I);
            Reversed.prepend(QString::number(I));
        }
        M.SetRows(Rows(Many));
        QVERIFY(!M.ApplyRows(Rows(Reversed), "itemId"));
        QCOMPARE(Ids(M), Reversed);
    }

    void LibraryPutsLikedMusicFirst() {
        LibraryModel Model;
        LibrarySnapshot Library;
        Library.Playlists = {Playlist{.Id = "PLx", .Title = "Road trip", .TrackCount = 10}, Playlist{.Id = "LM", .Title = "Liked", .TrackCount = 99}};
        Library.Albums = {Card{.Kind = ItemKind::Album, .Title = "Discovery", .BrowseId = "MPREb_2"}};
        Model.Show(Library);
        QCOMPARE(Model.rowCount(), 2);
        QCOMPARE(Model.get(0).value("title").toString(), QStringLiteral("Liked music"));
        QCOMPARE(Model.get(1).value("browseId").toString(), QStringLiteral("VLPLx"));
        Model.SetSection(QStringLiteral("albums"));
        Model.Show(Library);
        QCOMPARE(Model.get(0).value("kind").toString(), QStringLiteral("album"));
    }

    /** A synthetic signed-in library: liked songs + two playlists sharing a track, albums, artists. */
    static LibrarySnapshot SyntheticLibrary() {
        LibrarySnapshot L;
        Track Halo = MakeTrack("halo0000001", "Halo");
        Halo.Artists = {{"UCbey", "Beyoncé"}};
        Track Around = MakeTrack("around00001", "Around the World");
        Around.Artists = {{"UCdp", "Daft Punk"}};
        Around.Album = {"MPREb_hw", "Homework"};
        Track Zebra = MakeTrack("zebra000001", "Zebra");
        Zebra.Artists = {{"UCbh", "Beach House"}};
        L.Playlists = {Playlist{.Id = "PLroad", .Title = "Road trip", .Author = "Me", .TrackCount = 2, .Tracks = {Zebra, Around}},
                       Playlist{.Id = "LM", .Title = "Liked", .TrackCount = 2, .Tracks = {Halo, Around}}};
        L.Albums = {Card{.Kind = ItemKind::Album, .Title = "Discovery", .Subtitle = "Album • Daft Punk", .BrowseId = "MPREb_d", .Year = "2001"},
                    Card{.Kind = ItemKind::Album, .Title = "Bloom", .Subtitle = "Album • Beach House", .BrowseId = "MPREb_b", .Year = "2012"},
                    Card{.Kind = ItemKind::Album, .Title = "Écoute", .Subtitle = "Album • Ann", .BrowseId = "MPREb_e", .Year = "1999"}};
        L.Artists = {Card{.Kind = ItemKind::Artist, .Title = "Daft Punk", .BrowseId = "UCdp"}};
        return L;
    }

    void LibrarySongsAreUniqueLikedFirstAndFilterThroughSearchEngine() {
        const LibrarySnapshot Library = SyntheticLibrary();
        const SearchEngine Index(Library.Playlists); // the engine's own index, over the same playlists
        LibraryModel Model;
        Model.SetSongSearch([&](const std::string& Query) {
            std::vector<LibraryHit> Out;
            for (const SearchHit& H : Index.SearchLibraryWide(Query, 500)) {
                Out.push_back(LibraryHit{*H.Item, H.PlaylistId, H.Position, H.Score});
            }
            return Out;
        });
        Model.SetSection(QStringLiteral("songs"));
        Model.Show(Library);
        QCOMPARE(Model.rowCount(), 3); // "Around the World" is in two playlists: listed once
        QCOMPARE(Model.GetTotalCount(), 3);
        QCOMPARE(Model.get(0).value("title").toString(), QStringLiteral("Halo")); // liked songs first
        QCOMPARE(Model.get(2).value("title").toString(), QStringLiteral("Zebra"));
        QVERIFY(Model.get(0).contains("playable"));

        Model.SetFilter(QStringLiteral("beyonce")); // diacritics fold
        QCOMPARE(Model.rowCount(), 1);
        QCOMPARE(Model.get(0).value("videoId").toString(), QStringLiteral("halo0000001"));
        QCOMPARE(Model.GetTotalCount(), 3);
        Model.SetFilter(QStringLiteral("daft wor")); // as-you-type prefix on the last token
        QCOMPARE(Model.rowCount(), 1);
        QCOMPARE(Model.get(0).value("title").toString(), QStringLiteral("Around the World"));
        Model.SetFilter(QStringLiteral("qqqqqq"));
        QCOMPARE(Model.rowCount(), 0);

        Model.SetFilter({});
        Model.SetSort(QStringLiteral("title"));
        QCOMPARE(Model.get(0).value("title").toString(), QStringLiteral("Around the World"));
        Model.SetSort(QStringLiteral("artist"));
        QCOMPARE(Model.get(0).value("artistsText").toString(), QStringLiteral("Beach House"));
    }

    // ADR-0171: what the engine does around a mutation (a local edit through
    // LibraryCacheManager::Update, then the refresh's answer) reaches the library page.
    void LibraryUpdatesAfterEachMutationsLocalEdit() {
        QTemporaryDir Dir;
        EventBus Bus;
        LibraryCacheManager Cache(std::filesystem::path(Dir.path().toStdWString()) / "metadata.json");
        Cache.SetUpdatedCallback([&Bus](std::shared_ptr<const LibrarySnapshot> S) { Bus.Publish(Events::LibraryUpdated{std::move(S)}); });
        LibraryModel Model;
        Model.SubscribeTo(Bus);
        QVERIFY(*Cache.Publish(SyntheticLibrary()));
        QTRY_COMPARE(Model.rowCount(), 2); // Liked music + Road trip

        // Create, then add a known track to it: a row at once, then its count.
        QVERIFY(*Cache.Update([](LibrarySnapshot& S) { return LibraryEdits::AddCreatedPlaylist(S, "PLfresh", "Fresh", "", "PRIVATE", {}, {}); }));
        QTRY_COMPARE(Model.rowCount(), 3);
        QCOMPARE(Model.get(1).value("title").toString(), QStringLiteral("Fresh"));
        const LibrarySnapshot Known = *Cache.GetLibrary();
        QVERIFY(*Cache.Update([&Known](LibrarySnapshot& S) {
            return LibraryEdits::ApplyPlaylistEdits(S, "PLfresh", {PlaylistEdit{.Action = PlaylistEdit::Kind::AddVideo, .VideoId = "halo0000001"}},
                                                    [&Known](const std::string& Id) { return LibraryEdits::FindTrack(Known, Id); });
        }));
        QTRY_COMPARE(Model.get(1).value("trackCount").toInt(), 1);

        // Delete: the row goes.
        QVERIFY(*Cache.Update([](LibrarySnapshot& S) { return LibraryEdits::RemovePlaylist(S, "VLPLroad"); }));
        QTRY_COMPARE(Model.rowCount(), 2);

        // Unlike from the player: the song leaves liked songs, and with it the Songs tab.
        Model.SetSection(QStringLiteral("songs"));
        QCOMPARE(Model.rowCount(), 2);
        QVERIFY(*Cache.Update([](LibrarySnapshot& S) { return LibraryEdits::ApplyTrackRating(S, "around00001", LikeStatus::Indifferent, {}); }));
        QTRY_COMPARE(Model.rowCount(), 1);

        // Album removed: the Albums tab follows; the refresh's answer (the server's list) wins after.
        Model.SetSection(QStringLiteral("albums"));
        QCOMPARE(Model.rowCount(), 3);
        QVERIFY(*Cache.Update([](LibrarySnapshot& S) { return LibraryEdits::ApplyPlaylistRating(S, "OLAK5uy_x", LikeStatus::Indifferent, "MPREb_d"); }));
        QTRY_COMPARE(Model.rowCount(), 2);
        QVERIFY(*Cache.Update([](LibrarySnapshot& S) {
            S.Albums.push_back(Card{.Kind = ItemKind::Album, .Title = "Saved on the phone", .BrowseId = "MPREb_p"});
            return true;
        }));
        QTRY_COMPARE(Model.rowCount(), 3);
    }

    // ADR-0170: the sync indicator shows automatic syncs; only syncs the user waits on toast a failure.
    void SyncIndicatorShowsAutomaticSyncsAndToastsOnlyUserFacingFailures() {
        EngineBridge Bridge(nullptr);
        QSignalSpy Changed(&Bridge, &EngineBridge::syncChanged);
        QSignalSpy Toasts(&Bridge, &EngineBridge::toast);
        Bridge.ApplySyncProgress(Events::LibrarySyncProgress{.Stage = "playlists", .Done = 3, .Total = 12, .Trigger = SyncTrigger::SignIn});
        QVERIFY(Bridge.IsSyncing());
        QCOMPARE(Bridge.GetSyncStatus(), QStringLiteral("Syncing playlists 4/12"));
        QCOMPARE(Bridge.GetSyncTrigger(), QStringLiteral("sign-in"));
        Bridge.ApplySyncProgress(Events::LibrarySyncProgress{.Stage = "liked songs", .Done = 0, .Total = 1, .Trigger = SyncTrigger::FocusRegained});
        QCOMPARE(Bridge.GetSyncStatus(), QStringLiteral("Syncing liked songs…"));

        Bridge.ApplySyncProgress(Events::LibrarySyncProgress{.bFinished = true, .Error = "offline", .Trigger = SyncTrigger::Periodic});
        QVERIFY(!Bridge.IsSyncing());
        QVERIFY(Bridge.GetSyncTrigger().isEmpty());
        QCOMPARE(Toasts.count(), 0); // a background sync fails quietly and tries again later

        Bridge.ApplySyncProgress(Events::LibrarySyncProgress{.bFinished = true, .Error = "not signed in", .Trigger = SyncTrigger::Manual});
        QCOMPARE(Toasts.count(), 1);
        QCOMPARE(Toasts.last().at(0).toString(), QStringLiteral("Sign in to sync your library"));
        QCOMPARE(Changed.count(), 4);
        Bridge.OnApplicationStateChanged(Qt::ApplicationInactive); // no engine: nothing to forward, no crash
    }

    void LibraryCardsFilterAndSort() {
        LibraryModel Model;
        Model.SetSection(QStringLiteral("albums"));
        Model.Show(SyntheticLibrary());
        QCOMPARE(Model.rowCount(), 3);
        Model.SetSort(QStringLiteral("title"));
        QCOMPARE(Model.get(0).value("title").toString(), QStringLiteral("Bloom"));
        Model.SetSort(QStringLiteral("titleDesc"));
        QCOMPARE(Model.get(0).value("title").toString(), QStringLiteral("Écoute"));
        Model.SetSort(QStringLiteral("year"));
        QCOMPARE(Model.get(0).value("title").toString(), QStringLiteral("Bloom")); // newest first
        Model.SetSort(QStringLiteral("default"));

        Model.SetFilter(QStringLiteral("disc"));
        QCOMPARE(Model.rowCount(), 1);
        Model.SetFilter(QStringLiteral("daft")); // subtitle matches too
        QCOMPARE(Model.rowCount(), 1);
        QCOMPARE(Model.get(0).value("title").toString(), QStringLiteral("Discovery"));
        Model.SetFilter(QStringLiteral("ecou")); // diacritics and case fold
        QCOMPARE(Model.rowCount(), 1);
        Model.SetFilter(QStringLiteral("house bloom")); // every token, any order
        QCOMPARE(Model.rowCount(), 1);
        Model.SetFilter(QStringLiteral("bloom zzz"));
        QCOMPARE(Model.rowCount(), 0);
        QCOMPARE(Model.GetTotalCount(), 3);

        // "all" (library-scope search): playlists + albums + artists together.
        Model.SetFilter(QStringLiteral("daft"));
        Model.SetSection(QStringLiteral("all"));
        QCOMPARE(Model.rowCount(), 2); // the album and the artist
        Model.SetFilter(QStringLiteral("liked"));
        QCOMPARE(Model.rowCount(), 1);
        QCOMPARE(Model.get(0).value("playlistId").toString(), QStringLiteral("LM"));
    }

    void SearchSuggestionsDebounceCoalesceAndCache() {
        QStringList Requested;
        std::vector<std::function<void(Result<std::vector<std::string>>)>> Pending;
        SearchSuggestionsModel Model(
            [&](const QString& Prefix, std::function<void(Result<std::vector<std::string>>)> Done) {
                Requested << Prefix;
                Pending.push_back(std::move(Done));
            },
            {});
        Model.SetDebounceMs(30);
        Model.SetQuery(QStringLiteral("d"));
        Model.SetQuery(QStringLiteral("da"));
        Model.SetQuery(QStringLiteral("Daf"));
        QTRY_COMPARE(Requested.size(), 1); // only the text the typing paused on
        QCOMPARE(Requested[0], QStringLiteral("daf"));
        QVERIFY(Model.IsLoading());

        // Typing on while the request runs: nothing more goes out yet.
        Model.SetQuery(QStringLiteral("daft"));
        Model.SetQuery(QStringLiteral("daft p"));
        QTest::qWait(80);
        QCOMPARE(Requested.size(), 1);

        // The stale reply is cached but not shown; then only the latest text is fetched.
        std::thread([&] { Pending[0](std::vector<std::string>{"daft punk", "daft punk get lucky"}); }).join();
        QTRY_COMPARE(Requested.size(), 2);
        QCOMPARE(Requested[1], QStringLiteral("daft p"));
        QVERIFY(Model.GetSuggestions().isEmpty());
        std::thread([&] { Pending[1](std::vector<std::string>{"daft punk"}); }).join();
        QTRY_COMPARE(Model.GetSuggestions(), QStringList{QStringLiteral("daft punk")});

        // Back to a cached prefix: instant, no request.
        Model.SetQuery(QStringLiteral("daf"));
        QCOMPARE(Model.GetSuggestions().size(), 2);
        QTest::qWait(80);
        QCOMPARE(Requested.size(), 2);

        // A failure isn't retried in a loop.
        Model.SetQuery(QStringLiteral("xyz"));
        QTRY_COMPARE(Requested.size(), 3);
        std::thread([&] { Pending[2](MakeError(ErrorCode::NetworkUnavailable, "offline")); }).join();
        QTest::qWait(120);
        QCOMPARE(Requested.size(), 3);
        QCOMPARE(Model.GetFetchCount(), 3);

        Model.SetQuery({});
        QVERIFY(Model.GetSuggestions().isEmpty());
    }

    void RecentSearchesPersistLocallyAndClear() {
        QTemporaryDir Dir;
        const std::filesystem::path File = Dir.filePath(QStringLiteral("settings.json")).toStdWString();
        {
            Settings Store;
            (void)Store.Load(File);
            Store.Set<std::string>("ui.skin", "mine"); // someone else's key must survive our writes
            QVERIFY(Store.Save());
        }
        const auto NoFetch = [](const QString&, std::function<void(Result<std::vector<std::string>>)>) {};
        {
            SearchSuggestionsModel Model(NoFetch, File);
            Model.addRecent(QStringLiteral("daft punk"));
            Model.addRecent(QStringLiteral("  beach   house "));
            Model.addRecent(QStringLiteral("Daft Punk")); // the same search moves to the top
            QCOMPARE(Model.GetRecent(), (QStringList{QStringLiteral("Daft Punk"), QStringLiteral("beach house")}));
            Model.SetQuery(QStringLiteral("bea"));
            QCOMPARE(Model.GetRecent(), QStringList{QStringLiteral("beach house")}); // filtered while typing
            for (int I = 0; I < 30; ++I) {
                Model.addRecent(QStringLiteral("q%1").arg(I));
            }
            Model.SetQuery({});
            QCOMPARE(Model.GetRecent().size(), 20); // bounded
            Model.removeRecent(QStringLiteral("q29"));
            SearchSuggestionsModel::WaitForWrites();
        }
        {
            SearchSuggestionsModel Reloaded(NoFetch, File);
            QCOMPARE(Reloaded.GetRecent().size(), 19);
            QCOMPARE(Reloaded.GetRecent().first(), QStringLiteral("q28"));
            Reloaded.clearRecent();
            SearchSuggestionsModel::WaitForWrites();
        }
        SearchSuggestionsModel Cleared(NoFetch, File);
        QVERIFY(Cleared.GetRecent().isEmpty());
        Settings Store;
        QVERIFY(Store.Load(File));
        QCOMPARE(Store.Get<std::string>("ui.skin", ""), std::string("mine"));
    }

    static PlayRecord Play(const char* Instance, const char* VideoId, std::int64_t StartedAt, int OffsetMinutes = 60) {
        PlayRecord P;
        P.InstanceId = Instance;
        P.VideoId = VideoId;
        P.Title = std::string("Song ") + Instance;
        P.StartedAtUtc = StartedAt;
        P.UtcOffsetMinutes = OffsetMinutes;
        P.Artists = {{"UC1", "Ann"}};
        P.AlbumName = "Album";
        P.DurationMs = 213'000;
        return P;
    }

    void HistoryGroupsByLocalDayAndDeletes() {
        // "Now": Thursday 2026-11-26 12:00 at UTC+1.
        const std::int64_t Now = QDateTime(QDate(2026, 11, 26), QTime(11, 0), QTimeZone::UTC).toSecsSinceEpoch();
        const auto At = [](int Day, int Hour, int Minute) { return QDateTime(QDate(2026, 11, Day), QTime(Hour, Minute), QTimeZone::UTC).toSecsSinceEpoch(); };
        std::vector<PlayRecord> Stored = {
            Play("p1", "aaaaaaaaaaa", At(26, 9, 5)),          // today 10:05 local
            Play("p2", "bbbbbbbbbbb", At(25, 23, 30)),        // 00:30 local on the 26th: today, not yesterday
            Play("p3", "ccccccccccc", At(25, 12, 0)),         // yesterday
            Play("p4", "bad/id", At(23, 12, 0)),              // Monday
            Play("p5", "eeeeeeeeeee", At(2, 12, 0)),          // weeks ago: a date
        };
        int Loads = 0;
        QStringList Deleted;
        bool bFailNext = false;
        HistoryModel Model(
            [&](int, std::function<void(Result<std::vector<PlayRecord>>)> Done) {
                ++Loads;
                std::thread([&, Done] { Done(Stored); }).join();
            },
            [&](const QString& Id, std::function<void(Result<void>)> Done) {
                Deleted << (Id.isEmpty() ? QStringLiteral("<all>") : Id);
                if (bFailNext) {
                    Done(MakeError(ErrorCode::IoError, "disk"));
                    return;
                }
                if (Id.isEmpty()) {
                    Stored.clear();
                } else {
                    std::erase_if(Stored, [&](const PlayRecord& P) { return Q(P.InstanceId) == Id; });
                }
                Done({});
            });
        Model.SetNow(Now, 60);
        Model.reload();
        QTRY_COMPARE(Model.rowCount(), 5);
        QCOMPARE(Model.get(0).value("dayLabel").toString(), QStringLiteral("Today"));
        QCOMPARE(Model.get(1).value("dayLabel").toString(), QStringLiteral("Today"));
        QCOMPARE(Model.get(2).value("dayLabel").toString(), QStringLiteral("Yesterday"));
        QCOMPARE(Model.get(3).value("dayLabel").toString(), QLocale().dayName(1));
        QVERIFY(Model.get(4).value("dayLabel").toString().contains(QStringLiteral("2")));
        QCOMPARE(Model.get(0).value("timeLabel").toString(), QLocale().toString(QTime(10, 5), QLocale::ShortFormat));
        QCOMPARE(Model.get(0).value("artistsText").toString(), QStringLiteral("Ann"));
        QCOMPARE(Model.get(0).value("durationLabel").toString(), QStringLiteral("3:33"));
        QCOMPARE(Model.get(0).value("thumbnail").toString(), QStringLiteral("https://i.ytimg.com/vi/aaaaaaaaaaa/hqdefault.jpg"));
        QCOMPARE(Model.get(3).value("thumbnail").toString(), QString()); // not a video id: no URL built from it

        QSignalSpy DeletedSpy(&Model, &HistoryModel::deleted);
        Model.remove(1);
        QCOMPARE(Model.rowCount(), 4); // gone at once
        QTRY_COMPARE(DeletedSpy.count(), 1);
        QCOMPARE(Deleted.last(), QStringLiteral("p2"));
        QVERIFY(DeletedSpy.last().at(0).toBool());

        bFailNext = true;
        const int LoadsBefore = Loads;
        Model.remove(0);
        QTRY_COMPARE(DeletedSpy.count(), 2);
        QVERIFY(!DeletedSpy.last().at(0).toBool());
        QTRY_COMPARE(Model.rowCount(), 4); // the failure reloaded the truth
        QVERIFY(Loads > LoadsBefore);

        bFailNext = false;
        Model.clearAll();
        QCOMPARE(Model.rowCount(), 0);
        QTRY_COMPARE(DeletedSpy.count(), 3);
        QCOMPARE(Deleted.last(), QStringLiteral("<all>"));
        QTest::qWait(30);
        QCOMPARE(Model.rowCount(), 0);
    }

    void SearchKeepsItsChipsWhileFilteringAndHasNoFakeContinuation() {
        ShelfPageModel Model;
        Model.SetLoader([&](const QString&, const QString& Chip, const QString&, bool, std::function<void(Result<ShelfPageModel::Loaded>)> Done) {
            ShelfPage Page;
            Page.Shelves.push_back(Shelf{.Title = Chip.isEmpty() ? "Songs" : "Filtered"});
            Page.ContinuationToken = "tok";
            // A filtered response's chips point back to "all" (empty params here).
            Page.Chips = Chip.isEmpty() ? std::vector<std::pair<std::string, std::string>>{{"Songs", "pS"}, {"Albums", "pA"}}
                                        : std::vector<std::pair<std::string, std::string>>{{"Songs", ""}};
            Done(ShelfPageModel::Loaded{std::move(Page), std::nullopt});
        });
        Model.search(QStringLiteral("daft punk"));
        QTRY_COMPARE(Model.GetChips().size(), 2);
        QVERIFY(!Model.canFetchMore({})); // search has no continuation call: never re-run it as "more"
        Model.search(QStringLiteral("daft punk"), QStringLiteral("pA"));
        QTRY_COMPARE(Model.get(0).value("title").toString(), QStringLiteral("Filtered"));
        QCOMPARE(Model.GetChips().size(), 2);
        QCOMPARE(Model.GetChips()[1].toMap().value("params").toString(), QStringLiteral("pA"));
        Model.search(QStringLiteral("air"), QStringLiteral("pA")); // a new query takes its own chips
        QTRY_COMPARE(Model.GetChips().size(), 1);
    }

    void PlayerBridgeTracksTheSnapshot() {
        PlayerBridge Bridge(nullptr);
        QSignalSpy Track(&Bridge, &PlayerBridge::trackChanged);
        QSignalSpy Position(&Bridge, &PlayerBridge::positionChanged);
        PlaybackSnapshot S;
        S.Current = QueueItem{.Song = MakeTrack("aaaaaaaaaaa", "A"), .ItemId = 7};
        S.State = PlayerState::Playing;
        S.Position = std::chrono::milliseconds{1500};
        S.Duration = std::chrono::milliseconds{200000};
        S.Source = "native";
        Bridge.Apply(S);
        QCOMPARE(Track.count(), 1);
        QCOMPARE(Bridge.GetState(), QStringLiteral("playing"));
        QVERIFY(Bridge.IsPlaying());
        QCOMPARE(Bridge.GetTrack().value("title").toString(), QStringLiteral("A"));
        S.Position = std::chrono::milliseconds{2500};
        Bridge.Apply(S); // same item: position only
        QCOMPARE(Track.count(), 1);
        QCOMPARE(Position.count(), 2);
        QCOMPARE(Bridge.GetPosition(), qint64{2500});
        S.Current.reset();
        S.State = PlayerState::Idle;
        Bridge.Apply(S);
        QVERIFY(!Bridge.HasTrack());
        QCOMPARE(Track.count(), 2);
    }

    void PlayerBridgeSeeksOptimisticallyAndShowsBufferedRanges() {
        PlayerBridge Bridge(nullptr);
        PlaybackSnapshot S;
        S.Current = QueueItem{.Song = MakeTrack("aaaaaaaaaaa", "A"), .ItemId = 1};
        S.State = PlayerState::Paused;
        S.Position = std::chrono::milliseconds{10000};
        S.Duration = std::chrono::milliseconds{200000};
        S.BufferedRanges = {{0.0, 0.25}, {0.5, 0.6}};
        QSignalSpy Buffered(&Bridge, &PlayerBridge::bufferedChanged);
        Bridge.Apply(S);
        QCOMPARE(Buffered.count(), 1);
        const QVariantList Ranges = Bridge.GetBufferedRanges();
        QCOMPARE(Ranges.size(), 2);
        QCOMPARE(Ranges[0].toList()[1].toDouble(), 50000.0); // fractions become milliseconds
        QCOMPARE(Ranges[1].toList()[0].toDouble(), 100000.0);
        Bridge.Apply(S);
        QCOMPARE(Buffered.count(), 1); // unchanged ranges don't re-notify

        Bridge.seek(120000);
        QCOMPARE(Bridge.GetPosition(), qint64{120000}); // at once, before the engine answers
        Bridge.Apply(S); // a stale snapshot still at 10 s must not snap the bar back
        QCOMPARE(Bridge.GetPosition(), qint64{120000});
        S.Position = std::chrono::milliseconds{120400};
        Bridge.Apply(S); // the engine caught up: follow it again
        QCOMPARE(Bridge.GetPosition(), qint64{120400});
        S.Position = std::chrono::milliseconds{121000};
        Bridge.Apply(S);
        QCOMPARE(Bridge.GetPosition(), qint64{121000});
        Bridge.seek(999999999);
        QCOMPARE(Bridge.GetPosition(), qint64{200000}); // clamped to the track
    }

    // Review batch 4: trackChanged went out before the buffered ranges (and the like state) were
    // updated, so a handler saw the previous track's ranges.
    void PlayerBridgeTrackChangedSeesTheNewTracksBufferedRanges() {
        PlayerBridge Bridge(nullptr);
        PlaybackSnapshot S;
        S.Current = QueueItem{.Song = MakeTrack("aaaaaaaaaaa", "A"), .ItemId = 1};
        S.State = PlayerState::Playing;
        S.Duration = std::chrono::milliseconds{100000};
        S.BufferedRanges = {{0.0, 1.0}};
        Bridge.Apply(S);
        QVariantList SeenRanges;
        QString SeenTitle;
        connect(&Bridge, &PlayerBridge::trackChanged, &Bridge, [&] {
            SeenRanges = Bridge.GetBufferedRanges();
            SeenTitle = Bridge.GetTrack().value("title").toString();
        });
        S.Current = QueueItem{.Song = MakeTrack("bbbbbbbbbbb", "B"), .ItemId = 2};
        S.BufferedRanges = {{0.0, 0.1}};
        Bridge.Apply(S);
        QCOMPARE(SeenTitle, QStringLiteral("B"));
        QCOMPARE(SeenRanges.size(), 1);
        QCOMPARE(SeenRanges[0].toList()[1].toDouble(), 10000.0);
    }

    // ADR-0039: play/pause answers in the same frame, even while the engine is busy resolving.
    void PlayerBridgeTogglesPlayPauseOptimistically() {
        PlayerBridge Bridge(nullptr);
        PlaybackSnapshot S;
        S.Current = QueueItem{.Song = MakeTrack("aaaaaaaaaaa", "A"), .ItemId = 1};
        S.State = PlayerState::Playing;
        S.Duration = std::chrono::milliseconds{200000};
        Bridge.Apply(S);
        QCOMPARE(Bridge.GetVideoId(), QStringLiteral("aaaaaaaaaaa"));
        QSignalSpy Changed(&Bridge, &PlayerBridge::changed);
        Bridge.togglePause();
        QVERIFY(!Bridge.IsPlaying()); // the icon flips now
        QCOMPARE(Changed.count(), 1);
        Bridge.Apply(S); // a stale "playing" snapshot doesn't flip it back
        QVERIFY(!Bridge.IsPlaying());
        S.State = PlayerState::Paused;
        Bridge.Apply(S); // the engine agrees: follow it again
        QVERIFY(!Bridge.IsPlaying());
        S.State = PlayerState::Playing;
        Bridge.Apply(S); // e.g. a media key resumed it: no override left
        QVERIFY(Bridge.IsPlaying());

        // A new track (the engine's pending "Loading" snapshot) shows at once and counts as playing.
        S.Current = QueueItem{.Song = MakeTrack("bbbbbbbbbbb", "B"), .ItemId = 2};
        S.State = PlayerState::Loading;
        Bridge.Apply(S);
        QCOMPARE(Bridge.GetVideoId(), QStringLiteral("bbbbbbbbbbb"));
        QCOMPARE(Bridge.GetState(), QStringLiteral("loading"));
        QVERIFY(Bridge.IsPlaying());
        S.Current.reset();
        S.State = PlayerState::Idle;
        Bridge.Apply(S);
        QCOMPARE(Bridge.GetVideoId(), QString());
        Bridge.togglePause(); // nothing loaded: no optimistic state to show
        QVERIFY(!Bridge.IsPlaying());
    }

    void PlayerBridgeRatesOptimisticallyAndRevertsOnFailure() {
        std::function<void(Result<void>)> PendingRate;
        bool bSignedIn = false;
        PlayerBridge::Hooks H;
        H.IsSignedIn = [&] { return bSignedIn; };
        H.Rate = [&](const std::string&, const QString&, std::function<void(Result<void>)> Done) { PendingRate = std::move(Done); };
        PlayerBridge Bridge(nullptr, {}, H);
        QSignalSpy Toasts(&Bridge, &PlayerBridge::toast);
        PlaybackSnapshot S;
        S.Current = QueueItem{.Song = MakeTrack("aaaaaaaaaaa", "A"), .ItemId = 1};
        Bridge.Apply(S);
        QCOMPARE(Bridge.GetLike(), QStringLiteral("none"));

        Bridge.toggleLike(); // signed out: explained, nothing changes
        QCOMPARE(Bridge.GetLike(), QStringLiteral("none"));
        QCOMPARE(Toasts.count(), 1);
        QVERIFY(!PendingRate);

        bSignedIn = true;
        Bridge.toggleLike();
        QCOMPARE(Bridge.GetLike(), QStringLiteral("like"));
        PendingRate({}); // success: stays
        QTest::qWait(10);
        QCOMPARE(Bridge.GetLike(), QStringLiteral("like"));

        Bridge.toggleDislike();
        QCOMPARE(Bridge.GetLike(), QStringLiteral("dislike"));
        PendingRate(MakeError(ErrorCode::HttpError, "nope"));
        QTRY_COMPARE(Bridge.GetLike(), QStringLiteral("like")); // reverted
        QCOMPARE(Toasts.count(), 2);

        // Another track, then back: the session's rating sticks to the video id.
        S.Current = QueueItem{.Song = MakeTrack("bbbbbbbbbbb", "B"), .ItemId = 2};
        Bridge.Apply(S);
        QCOMPARE(Bridge.GetLike(), QStringLiteral("none"));
        S.Current = QueueItem{.Song = MakeTrack("aaaaaaaaaaa", "A"), .ItemId = 3};
        Bridge.Apply(S);
        QCOMPARE(Bridge.GetLike(), QStringLiteral("like"));
    }

    void PlayerBridgeRoutesTheSleepTimerAndShowsTheEngineState() {
        std::vector<std::pair<QString, long long>> Requests;
        PlayerBridge::Hooks H;
        H.SetSleepTimer = [&](const QString& Mode, std::chrono::milliseconds Length) { Requests.emplace_back(Mode, Length.count()); };
        PlayerBridge Bridge(nullptr, {}, H);
        QSignalSpy Changed(&Bridge, &PlayerBridge::sleepTimerChanged);
        QSignalSpy Toasts(&Bridge, &PlayerBridge::toast);

        // Requests go to the hook (the engine in the app); the state waits for the engine's answer.
        Bridge.startSleepTimer(15);
        Bridge.startSleepTimer(0);     // clamped to 1 minute
        Bridge.startSleepTimer(10000); // clamped to 24 hours
        Bridge.sleepAtEndOfTrack();
        Bridge.cancelSleepTimer();
        QCOMPARE(Requests.size(), size_t{5});
        QCOMPARE(Requests[0], std::make_pair(QStringLiteral("duration"), 15LL * 60000));
        QCOMPARE(Requests[1].second, 60000LL);
        QCOMPARE(Requests[2].second, 24LL * 3600000);
        QCOMPARE(Requests[3].first, QStringLiteral("endOfTrack"));
        QCOMPARE(Requests[4].first, QStringLiteral("off"));
        QVERIFY(!Bridge.IsSleepTimerActive());
        QCOMPARE(Changed.count(), 0);

        // The engine's state shows as is; a repeat changes nothing.
        using namespace std::chrono_literals;
        const SleepTimerState Running{.Mode = SleepTimerMode::Duration, .Remaining = 8s, .Length = 60s, .bFading = true};
        Bridge.ApplySleepTimer(Running, false);
        Bridge.ApplySleepTimer(Running, false);
        QCOMPARE(Changed.count(), 1);
        QVERIFY(Bridge.IsSleepTimerActive());
        QCOMPARE(Bridge.GetSleepTimerMode(), QStringLiteral("duration"));
        QCOMPARE(Bridge.GetSleepTimerRemaining(), qint64{8000});
        QVERIFY(Bridge.IsSleepTimerFading());
        QCOMPARE(Toasts.count(), 0);

        // It fired: off, and a toast says why the music stopped.
        Bridge.ApplySleepTimer({}, true);
        QVERIFY(!Bridge.IsSleepTimerActive());
        QCOMPARE(Bridge.GetSleepTimerMode(), QStringLiteral("off"));
        QCOMPARE(Toasts.count(), 1);
        QCOMPARE(Toasts.at(0).at(0).toString(), QStringLiteral("Sleep timer: paused"));

        Bridge.ApplySleepTimer(SleepTimerState{.Mode = SleepTimerMode::EndOfTrack, .Remaining = 30s}, false);
        QCOMPARE(Bridge.GetSleepTimerMode(), QStringLiteral("endOfTrack"));
        Bridge.ApplySleepTimer({}, true);
        QCOMPARE(Toasts.at(1).at(0).toString(), QStringLiteral("Sleep timer: stopped at the end of the song"));
    }

    void PlayerBridgeDrivesShuffleRepeatAndSavesTheQueue() {
        QueueModel Queue;
        Queue.SetQueue({MakeTrack("aaaaaaaaaaa", "A"), MakeTrack("bbbbbbbbbbb", "B"), MakeTrack("aaaaaaaaaaa", "A again")}, 0,
                       QueueContext{.Type = QueueContext::Kind::Playlist, .Id = "PLx", .Title = "Mix"});
        bool bSignedIn = false;
        std::vector<std::string> SavedIds;
        std::string SavedTitle;
        std::function<void(Result<std::string>)> PendingSave;
        PlayerBridge::Hooks H;
        H.IsSignedIn = [&] { return bSignedIn; };
        H.CreatePlaylist = [&](const std::string& Title, const std::vector<std::string>& Ids, std::function<void(Result<std::string>)> Done) {
            SavedTitle = Title;
            SavedIds = Ids;
            PendingSave = std::move(Done);
        };
        PlayerBridge Bridge(&Queue, {}, H);
        QCOMPARE(Bridge.GetQueueLength(), 3);
        QCOMPARE(Bridge.GetQueueContext().value("kind").toString(), QStringLiteral("playlist"));
        QCOMPARE(Bridge.GetQueueContext().value("title").toString(), QStringLiteral("Mix"));

        QSignalSpy QueueState(&Bridge, &PlayerBridge::queueStateChanged);
        Bridge.setShuffle(true);
        QVERIFY(Queue.IsShuffled());
        QVERIFY(Bridge.IsShuffled());
        Bridge.cycleRepeat();
        QCOMPARE(Bridge.GetRepeat(), QStringLiteral("all"));
        Bridge.cycleRepeat();
        QCOMPARE(Queue.GetRepeat(), RepeatMode::One);
        Bridge.cycleRepeat();
        QCOMPARE(Bridge.GetRepeat(), QStringLiteral("off"));
        QCOMPARE(QueueState.count(), 4);

        QSignalSpy Saved(&Bridge, &PlayerBridge::queueSaved);
        QVERIFY(!Bridge.saveQueueAsPlaylist(QStringLiteral("Road trip"))); // signed out
        QCOMPARE(Saved.count(), 1);
        QCOMPARE(Saved.at(0).at(0).toBool(), false);
        QVERIFY(Saved.at(0).at(1).toString().contains(QStringLiteral("Sign in")));

        bSignedIn = true;
        QVERIFY(Bridge.saveQueueAsPlaylist(QStringLiteral("  Road trip ")));
        QVERIFY(Bridge.IsSavingQueue());
        QVERIFY(!Bridge.saveQueueAsPlaylist(QStringLiteral("again"))); // one at a time
        QCOMPARE(SavedTitle, std::string("Road trip"));
        QCOMPARE(SavedIds.size(), std::size_t{2}); // duplicates dropped
        PendingSave(std::string("PLnew"));
        QTRY_COMPARE(Saved.count(), 2);
        QCOMPARE(Saved.at(1).at(0).toBool(), true);
        QCOMPARE(Saved.at(1).at(2).toString(), QStringLiteral("PLnew"));
        QVERIFY(!Bridge.IsSavingQueue());
    }

    void PlayerBridgePersistsVolumeMuteAndMiniPlayerPosition() {
        QTemporaryDir Dir;
        const std::filesystem::path File = Dir.filePath(QStringLiteral("settings.json")).toStdWString();
        {
            Settings Other; // a key owned by someone else must survive our writes
            QVERIFY(Other.Load(File));
            Other.Set("ui.theme", std::string("nord"));
            QVERIFY(Other.Save());
        }
        PlayerBridge::Hooks H;
        {
            PlayerBridge Bridge(nullptr, File, H);
            QCOMPARE(Bridge.GetVolume(), 1.0);
            Bridge.setVolume(0.4);
            Bridge.setMuted(true);
            QCOMPARE(Bridge.GetVolume(), 0.4); // kept while muted
            Bridge.setMiniPlayerPosition(QPoint(120, 340));
            QVERIFY(Bridge.IsMiniPlayerPositionSaved());
        } // destruction flushes the debounced save
        PlayerBridge Reloaded(nullptr, File, H);
        QCOMPARE(Reloaded.GetVolume(), 0.4);
        QVERIFY(Reloaded.IsMuted());
        QCOMPARE(Reloaded.GetMiniPlayerPosition(), QPoint(120, 340));
        Reloaded.setVolume(0.6); // moving the slider unmutes
        QVERIFY(!Reloaded.IsMuted());
        Settings Check;
        QVERIFY(Check.Load(File));
        QCOMPARE(Check.Get<std::string>("ui.theme", ""), std::string("nord"));
    }

    void RelatedLoadsLazilyOncePerTrack() {
        RelatedModel Model;
        QStringList Calls;
        std::vector<std::function<void(Result<ShelfPage>)>> Pending;
        Model.SetLoader([&](const QString& Id, std::function<void(Result<ShelfPage>)> Done) {
            Calls.push_back(Id);
            Pending.push_back(std::move(Done));
        });
        Model.SetVideoId(QStringLiteral("aaaaaaaaaaa"));
        QVERIFY(Calls.isEmpty()); // tab not shown: nothing fetched
        Model.SetActive(true);
        QCOMPARE(Calls.size(), 1);
        Model.SetVideoId(QStringLiteral("bbbbbbbbbbb")); // changed while in flight: waits for the first
        QCOMPARE(Calls.size(), 1);
        ShelfPage Page;
        Page.Shelves.push_back(Shelf{.Title = "You might also like"});
        Pending[0](Page); // stale (for a): dropped, then b is requested
        QTRY_COMPARE(Calls.size(), 2);
        QCOMPARE(Calls[1], QStringLiteral("bbbbbbbbbbb"));
        QCOMPARE(Model.rowCount(), 0);
        Pending[1](Page);
        QTRY_COMPARE(Model.rowCount(), 1);
        QVERIFY(Model.IsLoaded());
        QCOMPARE(Model.get(0).value("title").toString(), QStringLiteral("You might also like"));
        Model.SetActive(false);
        Model.SetActive(true); // flipping tabs doesn't refetch
        QCOMPARE(Calls.size(), 2);

        Model.SetVideoId(QStringLiteral("ccccccccccc"));
        QCOMPARE(Calls.size(), 3);
        Pending[2](MakeError(ErrorCode::HttpError, "boom"));
        QTRY_COMPARE(Model.GetError(), QStringLiteral("boom"));
        Model.SetActive(false);
        Model.SetActive(true); // no automatic retry loop after an error
        QCOMPARE(Calls.size(), 3);
        Model.reload();
        QCOMPARE(Calls.size(), 4);
    }

    void PaletteFindsDominantVibrantAndAReadableDark() {
        // 70% muddy blue, 20% saturated orange, 10% grey.
        QImage Image(100, 100, QImage::Format_RGB32);
        Image.fill(QColor(40, 60, 110));
        for (int Y = 0; Y < 20; ++Y) { for (int X = 0; X < 100; ++X) { Image.setPixelColor(X, Y, QColor(250, 120, 20)); } }
        for (int Y = 20; Y < 30; ++Y) { for (int X = 0; X < 100; ++X) { Image.setPixelColor(X, Y, QColor(128, 128, 128)); } }
        const ArtPalette P = ExtractPalette(Image);
        QVERIFY(P.bValid);
        QVERIFY(P.Dominant.blue() > P.Dominant.red()); // the blue majority
        QVERIFY(P.Vibrant.red() > 200 && P.Vibrant.blue() < 80); // the orange accent
        QVERIFY(qAbs(P.Muted.red() - P.Muted.green()) < 10); // the grey
        const double Contrast = 1.05 / (RelativeLuminance(P.Dark) + 0.05);
        QVERIFY2(Contrast >= 7.0, qPrintable(QString::number(Contrast))); // white text on Dark is AAA
        QCOMPARE(P.Dark.hue() / 10, P.Dominant.hue() / 10); // same hue family, just darker
        QVERIFY(!ExtractPalette(QImage()).bValid);
    }

    void DecoderRefusesHugeAndBrokenImages() {
        QVERIFY(DecodeImage(QByteArray("not an image"), {}).isNull());
        QImage Big(5000, 10, QImage::Format_RGB32); // over the 4096 px cap
        Big.fill(Qt::red);
        QByteArray Png;
        QBuffer Out(&Png);
        Out.open(QIODevice::WriteOnly);
        Big.save(&Out, "PNG");
        QVERIFY(DecodeImage(Png, {}).isNull());
        QImage Ok(400, 400, QImage::Format_RGB32);
        Ok.fill(Qt::blue);
        QByteArray OkPng;
        QBuffer OkOut(&OkPng);
        OkOut.open(QIODevice::WriteOnly);
        Ok.save(&OkOut, "PNG");
        QCOMPARE(DecodeImage(OkPng, QSize(100, 100)).size(), QSize(100, 100)); // scaled while decoding
        QCOMPARE(ThumbnailImageProvider::SourceFor(QStringLiteral("https://i.ytimg.com/vi/x/a.jpg?b=1&c=2"), 226),
                 QStringLiteral("image://thumb/226/https%3A%2F%2Fi.ytimg.com%2Fvi%2Fx%2Fa.jpg%3Fb%3D1%26c%3D2"));
    }

    void ThemeAcceptsOnlyAllowlistedWellFormedTokens() {
        const auto TOwner = Theme::MakeStandalone();
        Theme& T = *TOwner;
        const QColor DefaultAccent = T.GetAccent();
        const QStringList Problems = T.Load(QJsonDocument::fromJson(QByteArray(
            "{ \"name\": \"Nord\", \"colors\": {\"accent\": \"#88C0D0\", \"background\": \"#2e3440\", \"surface\": \"red\", \"evil\": \"#000\", \"textPrimary\": \"url(https://x)\", \"divider\": \"#2688C0D0\"}, \"fontFamily\": \"../../fonts/x.ttf\", \"spacing\": {\"m\": 14, \"l\": 9999, \"hack\": 1}, \"motion\": {\"normal\": \"fast\"}, \"script\": \"Qt.openUrlExternally('x')\" }")).object());
        QCOMPARE(T.GetName(), QStringLiteral("Nord"));
        QCOMPARE(T.GetAccent(), QColor("#88C0D0"));
        QVERIFY(T.GetAccent() != DefaultAccent);
        QCOMPARE(T.GetBackground(), QColor("#2e3440"));
        QCOMPARE(T.GetDivider().alpha(), 0x26); // #AARRGGBB honoured
        QCOMPARE(T.GetSpacing().value("m").toInt(), 14);
        QCOMPARE(T.GetSpacing().value("l").toInt(), 16); // out of range: default kept
        QCOMPARE(T.GetFontFamily(), QStringLiteral("Segoe UI Variable Text")); // paths are not font names
        QVERIFY(T.GetSurface() != QColor(Qt::red)); // colour names are not accepted
        // Every rejection is reported (surface, evil, textPrimary, fontFamily, l, hack, motion.normal, script).
        QCOMPARE(Problems.size(), 8);
        const QJsonObject Out = T.ToJson();
        QCOMPARE(Out.value("colors").toObject().value("accent").toString(), QStringLiteral("#88c0d0"));
        T.Reset();
        QCOMPARE(T.GetAccent(), DefaultAccent);
    }

    // 9.8: Windows "animations off" and contrast themes layer over any theme and come off again.
    void ThemeSystemOverridesLayerOverTheTheme() {
        const auto Owner = Theme::MakeStandalone();
        Theme& T = *Owner;
        const QColor OwnBackground = T.GetBackground();
        QVERIFY(T.GetMotion().value("normal").toInt() > 0);
        T.SetSystemOverrides(true, {{"background", QColor("#000000")}, {"textPrimary", QColor("#ffffff")}, {"focus", QColor("#ffff00")}});
        QCOMPARE(T.GetMotion().value("normal").toInt(), 0);
        QCOMPARE(T.GetMotion().value("slow").toInt(), 0);
        QCOMPARE(T.GetBackground(), QColor("#000000"));
        QCOMPARE(T.GetFocus(), QColor("#ffff00"));
        QVERIFY(T.ToJson().value("motion").toObject().value("normal").toInt() > 0); // export keeps the theme's own values
        QCOMPARE(QColor(T.ToJson().value("colors").toObject().value("background").toString()), OwnBackground);
        T.Load(QJsonObject{{"colors", QJsonObject{{"background", "#123456"}}}});
        QCOMPARE(T.GetBackground(), QColor("#000000")); // a theme change doesn't punch through
        T.SetSystemOverrides(false, {});
        QCOMPARE(T.GetBackground(), QColor("#123456"));
        QVERIFY(T.GetMotion().value("normal").toInt() > 0);
    }

    // ADR-0150: the user's speed scales every motion token; "off" (or Windows' setting) zeroes them all.
    void ThemeMotionScalesWithTheSpeedSettingAndTurnsOff() {
        const auto Owner = Theme::MakeStandalone();
        Theme& T = *Owner;
        const QVariantMap Normal = T.GetMotion();
        for (const char* Key : {"fast", "normal", "slow", "page", "panel", "list", "shimmer", "spinner", "ambient", "splash"}) {
            QVERIFY2(Normal.value(Key).toInt() > 0, Key);
        }
        QCOMPARE(Normal.value("normal").toInt(), 200);
        T.SetUserMotion(Theme::SpeedScale("fast"), true);
        QCOMPARE(T.GetMotion().value("normal").toInt(), 120);
        QCOMPARE(T.GetMotion().value("panel").toInt(), 156);
        T.SetUserMotion(Theme::SpeedScale("relaxed"), true);
        QCOMPARE(T.GetMotion().value("normal").toInt(), 300);
        QCOMPARE(T.GetMotionScale(), 1.5);
        QVERIFY(T.IsAnimationsEnabled());
        T.SetUserMotion(Theme::SpeedScale("relaxed"), false);
        QVERIFY(!T.IsAnimationsEnabled());
        const QVariantMap Off = T.GetMotion();
        for (auto It = Off.begin(); It != Off.end(); ++It) {
            QVERIFY2(It.value().toInt() == 0, qPrintable(It.key()));
        }
        QCOMPARE(T.ToJson().value("motion").toObject().value("normal").toInt(), 200); // exports keep the theme's values
        T.SetUserMotion(1.0, true);
        T.SetSystemOverrides(true, {});
        QVERIFY(!T.IsAnimationsEnabled()); // Windows "Animation effects" off wins over the user's "on"
        QCOMPARE(T.GetMotion().value("page").toInt(), 0);
        T.SetSystemOverrides(false, {});
        QCOMPARE(T.GetMotion().value("page").toInt(), 220);
        QCOMPARE(Theme::SpeedScale("bogus"), 1.0);
        T.SetUserMotion(99.0, true); // clamped
        QCOMPARE(T.GetMotionScale(), 3.0);
    }

    // ADR-0151: the surface tokens are allowlisted like every other token, with ranges.
    void ThemeSurfaceTokensAreAllowlistedAndValidated() {
        const auto Owner = Theme::MakeStandalone();
        Theme& T = *Owner;
        QVERIFY(T.GetAcrylic().alpha() < 255); // translucent by default
        QVERIFY(T.GetVisualizerAcrylic().alpha() < 255);                             // ADR-0161, the base tint over the visualizer
        QCOMPARE(T.GetVisualizer().value("resolution").toDouble(), 0.25);            // the default theme defines both groups
        QCOMPARE(T.GetMaterial().value("blur").toInt(), 48);
        QVERIFY(Theme::ColourTokens().contains("acrylic") && Theme::ColourTokens().contains("hairline"));
        const QStringList Problems = T.Load(QJsonDocument::fromJson(QByteArray(
            "{ \"colors\": {\"acrylic\": \"#80000000\", \"shadow\": \"black\"}, \"material\": {\"blur\": 20, \"saturation\": 5, \"glow\": 1}, \"motion\": {\"panel\": 300, \"list\": -1} }")).object());
        QCOMPARE(T.GetAcrylic(), QColor::fromRgba(0x80000000));
        QCOMPARE(T.GetMaterial().value("blur").toInt(), 20);
        QCOMPARE(T.GetMaterial().value("saturation").toDouble(), 0.35); // out of range: default kept
        QCOMPARE(T.GetMotion().value("panel").toInt(), 300);
        QCOMPARE(T.GetMotion().value("list").toInt(), 180);
        QCOMPARE(Problems.size(), 4); // shadow, saturation, glow, list
        QCOMPARE(T.ToJson().value("material").toObject().value("blur").toInt(), 20);
        // Every built-in theme defines the new tokens (and loads without a single problem).
        for (const char* File : {":/qt/qml/YtmDesktop/resources/themes/amoled.json", ":/qt/qml/YtmDesktop/resources/themes/nord.json",
                                 ":/qt/qml/YtmDesktop/resources/themes/catppuccin_mocha.json", ":/qt/qml/YtmDesktop/resources/themes/daylight.json"}) {
            QFile F(QString::fromLatin1(File));
            QVERIFY2(F.open(QIODevice::ReadOnly), File);
            const QJsonObject Doc = QJsonDocument::fromJson(F.readAll()).object();
            for (const char* Token : {"acrylic", "acrylicRaised", "hairline", "shadow", "visualizerAcrylic"}) {
                QVERIFY2(Doc.value("colors").toObject().contains(Token), File);
            }
            QVERIFY2(Doc.value("motion").toObject().size() == 10, File);
            QVERIFY2(Doc.value("material").toObject().size() == 3, File);
            QVERIFY2(Doc.value("visualizer").toObject().size() == 2, File); // ADR-0161: opacity, resolution
            const auto Built = Theme::MakeStandalone();
            QCOMPARE(Built->Load(Doc), QStringList());
        }
    }

    // Review batch 4: filled buttons put 14 px accentText labels on the accent (white on #e8445a
    // was 3.9:1), and text buttons put accent text on the background. WCAG AA needs 4.5:1 for both.
    void EveryBuiltInThemeKeepsAccentLabelsAtWcagAa() {
        const auto Contrast = [](const QColor& A, const QColor& B) {
            const double La = RelativeLuminance(A), Lb = RelativeLuminance(B);
            return (std::max(La, Lb) + 0.05) / (std::min(La, Lb) + 0.05);
        };
        const auto Check = [&](const Theme& T, const QString& Name) {
            const double OnAccent = Contrast(T.GetAccentText(), T.GetAccent());
            const double AccentOnBackground = Contrast(T.GetAccent(), T.GetBackground());
            QVERIFY2(OnAccent >= 4.5, qPrintable(Name + QStringLiteral(": accentText on accent ") + QString::number(OnAccent)));
            QVERIFY2(AccentOnBackground >= 4.5, qPrintable(Name + QStringLiteral(": accent on background ") + QString::number(AccentOnBackground)));
        };
        Check(*Theme::MakeStandalone(), QStringLiteral("Default Dark"));
        for (const char* File : {":/qt/qml/YtmDesktop/resources/themes/amoled.json", ":/qt/qml/YtmDesktop/resources/themes/nord.json",
                                 ":/qt/qml/YtmDesktop/resources/themes/catppuccin_mocha.json", ":/qt/qml/YtmDesktop/resources/themes/daylight.json"}) {
            QFile F(QString::fromLatin1(File));
            QVERIFY2(F.open(QIODevice::ReadOnly), File);
            const auto Built = Theme::MakeStandalone();
            QCOMPARE(Built->Load(QJsonDocument::fromJson(F.readAll()).object()), QStringList());
            Check(*Built, QString::fromLatin1(File));
        }
    }

    // ADR-0315 / ADR-0317: every built-in keeps its body text readable on the page and on raised
    // surfaces, and the snackbar action (inverseAccent on the inverse plate) at AA. Daylight is light.
    void EveryBuiltInThemeKeepsTextAndSnackbarActionAtWcagAa() {
        const auto Contrast = [](const QColor& A, const QColor& B) {
            const double La = RelativeLuminance(A), Lb = RelativeLuminance(B);
            return (std::max(La, Lb) + 0.05) / (std::min(La, Lb) + 0.05);
        };
        const auto Opaque = [](QColor C) {
            C.setAlpha(255);
            return C;
        };
        const auto Check = [&](const Theme& T, const QString& Name) {
            const auto Need = [&](const QColor& Fg, const QColor& Bg, const char* What) {
                const double Ratio = Contrast(Fg, Bg);
                QVERIFY2(Ratio >= 4.5, qPrintable(Name + QStringLiteral(": ") + QLatin1String(What) + QStringLiteral(" ") + QString::number(Ratio)));
            };
            Need(T.GetTextPrimary(), T.GetBackground(), "textPrimary on background");
            Need(T.GetTextPrimary(), T.GetSurfaceRaised(), "textPrimary on surfaceRaised");
            Need(T.GetTextSecondary(), T.GetBackground(), "textSecondary on background");
            Need(T.GetTextSecondary(), T.GetSurfaceRaised(), "textSecondary on surfaceRaised");
            // The snackbar plate is textPrimary; its label is the background colour.
            Need(T.GetBackground(), Opaque(T.GetTextPrimary()), "snackbar label");
            Need(T.GetInverseAccent(), Opaque(T.GetTextPrimary()), "inverseAccent on the snackbar");
            // Not grey: the action keeps a hue, unlike the label beside it.
            QVERIFY2(T.GetInverseAccent().hslSaturationF() > 0.2, qPrintable(Name + QStringLiteral(": inverseAccent is grey")));
        };
        Check(*Theme::MakeStandalone(), QStringLiteral("Default Dark"));
        for (const char* File : {":/qt/qml/YtmDesktop/resources/themes/amoled.json", ":/qt/qml/YtmDesktop/resources/themes/nord.json",
                                 ":/qt/qml/YtmDesktop/resources/themes/catppuccin_mocha.json", ":/qt/qml/YtmDesktop/resources/themes/daylight.json"}) {
            QFile F(QString::fromLatin1(File));
            QVERIFY2(F.open(QIODevice::ReadOnly), File);
            const auto Built = Theme::MakeStandalone();
            QCOMPARE(Built->Load(QJsonDocument::fromJson(F.readAll()).object()), QStringList());
            QVERIFY2(Built->ToJson().value("colors").toObject().contains("inverseAccent"), File);
            Check(*Built, QString::fromLatin1(File));
            QCOMPARE(Built->IsDark(), !QString::fromLatin1(File).contains("daylight"));
        }
    }

    // ADR-0317: a theme that doesn't define inverseAccent, or defines an unreadable one, still gets
    // a readable action: its own hue, moved in lightness until it reaches 4.5:1.
    void InverseAccentIsMadeReadableWhenAThemeGetsItWrong() {
        const auto T = Theme::MakeStandalone();
        QCOMPARE(T->Load(QJsonDocument::fromJson(QByteArray("{\"colors\": {\"textPrimary\": \"#eceff4\", \"inverseAccent\": \"#88c0d0\"}}")).object()),
                 QStringList());
        const QColor Action = T->GetInverseAccent();
        const double La = RelativeLuminance(Action), Lb = RelativeLuminance(QColor("#eceff4"));
        QVERIFY((std::max(La, Lb) + 0.05) / (std::min(La, Lb) + 0.05) >= 4.5);
        QVERIFY(Action.lightnessF() < QColor("#88c0d0").lightnessF()); // darker on a light plate
        QVERIFY(std::abs(Action.hslHueF() - QColor("#88c0d0").hslHueF()) < 0.05); // same hue
        // A theme without the token at all (an old import) still gets the readable default.
        const auto Old = Theme::MakeStandalone();
        QCOMPARE(Old->Load(QJsonDocument::fromJson(QByteArray("{\"colors\": {\"textPrimary\": \"#ffffff\"}}")).object()), QStringList());
        const double Lo = RelativeLuminance(Old->GetInverseAccent());
        QVERIFY((1.05) / (Lo + 0.05) >= 4.5);
    }

    // ADR-0316: "follow the system" keeps a light and a dark choice and applies the one for the mode.
    void ThemeFollowsSystemLightAndDark() {
        QTemporaryDir Dir;
        const std::filesystem::path Themes = Dir.filePath("themes").toStdWString();
        const std::filesystem::path SettingsFile = Dir.filePath("settings.json").toStdWString();
        const auto Owner = Theme::MakeStandalone();
        {
            ThemeManager M(*Owner, Themes, SettingsFile);
            QVERIFY(M.isDark(QStringLiteral("builtin:nord")));
            QVERIFY(!M.isDark(QStringLiteral("builtin:daylight")));
            QVERIFY(M.apply(QStringLiteral("builtin:nord")));
            QSignalSpy Follow(&M, &ThemeManager::followChanged);
            M.setFollowSystem(true);
            QVERIFY(Follow.count() >= 1);
            QCOMPARE(M.GetDarkThemeId(), QStringLiteral("builtin:nord")); // the theme in use keeps its place
            QCOMPARE(M.GetLightThemeId(), QStringLiteral("builtin:daylight")); // no System colours here
            QCOMPARE(M.GetCurrentId(), QStringLiteral("builtin:nord"));        // the system is dark
            M.SetSystemDark(false);
            QCOMPARE(M.GetCurrentId(), QStringLiteral("builtin:daylight"));
            QCOMPARE(Owner->GetName(), QStringLiteral("Daylight"));
            // Choosing a dark theme while the system is light fills the dark slot, and keeps the light one.
            QVERIFY(M.choose(QStringLiteral("builtin:amoled")));
            QCOMPARE(M.GetDarkThemeId(), QStringLiteral("builtin:amoled"));
            QCOMPARE(M.GetCurrentId(), QStringLiteral("builtin:daylight"));
            M.SetSystemDark(true);
            QCOMPARE(M.GetCurrentId(), QStringLiteral("builtin:amoled"));
            QVERIFY(!M.choose(QStringLiteral("builtin:../nope")));
            // Android 12+: System colours become the light default.
            M.SetSystemColours(DynamicColourTheme::Build(DynamicColourTheme::TonesFromSeed(QColor("#3b6ea5")), false));
            QCOMPARE(M.GetLightThemeId(), QStringLiteral("builtin:system"));
            M.SetSystemDark(false);
            QCOMPARE(M.GetCurrentId(), QStringLiteral("builtin:system"));
            M.SetSystemColours({}); // gone again: Daylight
            QCOMPARE(M.GetCurrentId(), QStringLiteral("builtin:daylight"));
            M.SetSystemDark(true);
        }
        // Persisted: a restart follows again, with the same slots.
        const auto FreshOwner = Theme::MakeStandalone();
        ThemeManager Restarted(*FreshOwner, Themes, SettingsFile);
        Restarted.RestoreSaved();
        QVERIFY(Restarted.IsFollowingSystem());
        QCOMPARE(Restarted.GetDarkThemeId(), QStringLiteral("builtin:amoled"));
        QCOMPARE(Restarted.GetCurrentId(), QStringLiteral("builtin:amoled")); // a new manager assumes dark
        // Off again: choose() is a plain apply, and the slots stay for next time.
        Restarted.setFollowSystem(false);
        QVERIFY(Restarted.choose(QStringLiteral("builtin:daylight")));
        QCOMPARE(Restarted.GetCurrentId(), QStringLiteral("builtin:daylight"));
        Restarted.SetSystemDark(false);
        Restarted.SetSystemDark(true);
        QCOMPARE(Restarted.GetCurrentId(), QStringLiteral("builtin:daylight")); // not following: no change
        // A slot naming a deleted theme falls back to the slot's default.
        const QString Edited = Restarted.saveAs(QStringLiteral("Mine"));
        QVERIFY(!Edited.isEmpty());
        Restarted.setFollowSystem(true);
        QVERIFY(Restarted.choose(Edited)); // light (a copy of Daylight)
        QCOMPARE(Restarted.GetLightThemeId(), Edited);
        QVERIFY(Restarted.remove(Edited));
        QCOMPARE(Restarted.GetLightThemeId(), QStringLiteral("builtin:daylight"));
    }

    // ADR-0318: the phone's file picker goes through MobilePlatform; off Android a simulated pick
    // answers, and without one the caller falls back to Qt's dialog.
    void MobilePlatformPicksFilesAndReportsTheCertificate() {
        MobilePlatform& P = MobilePlatform::Instance();
        QVERIFY(P.simulate({{"reset", true}}));
        QVERIFY(!P.pickFile(QStringLiteral("theme"), {QStringLiteral("application/json")})); // no native picker on the desktop
        QVERIFY(!P.IsPickingFile());
        QSignalSpy Picked(&P, &MobilePlatform::filePicked);
        QTemporaryDir Dir;
        const QString Local = QUrl::fromLocalFile(Dir.filePath("mine.ytmtheme")).toString();
        QVERIFY(P.simulate({{"pickedFile", Local}}));
        QVERIFY(P.pickFile(QStringLiteral("theme"), {QStringLiteral("application/json")}));
        QVERIFY(P.IsPickingFile());
        QVERIFY(Picked.wait(1000));
        QCOMPARE(Picked.at(0).at(0).toString(), QStringLiteral("theme"));
        QCOMPARE(Picked.at(0).at(1).toUrl(), QUrl(Local));
        QVERIFY(!P.IsPickingFile());
        // Only local files come through; a cancelled pick answers with an empty URL.
        QVERIFY(P.simulate({{"pickedFile", "https://example.invalid/x.json"}}));
        QVERIFY(P.pickFile(QStringLiteral("theme"), {}));
        QVERIFY(Picked.wait(1000));
        QVERIFY(Picked.at(1).at(1).toUrl().isEmpty());
        P.DeliverPickedFile(QUrl::fromLocalFile(Local)); // nobody waiting: ignored
        QCOMPARE(Picked.count(), 2);
        // The signing certificate (ADR-0261): empty on the desktop until simulated.
        QVERIFY(P.GetSigningCertificateSha256().isEmpty());
        QVERIFY(P.simulate({{"signingCertificate", "AB:CD"}}));
        QCOMPARE(P.GetSigningCertificateSha256(), QStringLiteral("AB:CD"));
        QVERIFY(P.simulate({{"reset", true}}));
        QVERIFY(P.GetSigningCertificateSha256().isEmpty());
    }

    // ADR-0318: the phone's data and haptics settings are allowlisted, validated and applied live.
    void PhoneDataAndHapticsSettingsValidateAndApply() {
        QTemporaryDir Dir;
        SettingsBridge Bridge(Dir.filePath("settings.json").toStdWString(), nullptr);
        QCOMPARE(Bridge.value("downloads.wifi_only").toBool(), true);
        QCOMPARE(Bridge.value("network.mobile_quality").toString(), QStringLiteral("normal"));
        QCOMPARE(Bridge.value("network.mobile_prefetch").toBool(), false);
        QCOMPARE(Bridge.value("downloads.quality").toString(), QStringLiteral("normal"));
        QVERIFY(!Bridge.setValue("network.mobile_quality", QStringLiteral("lossless")).isEmpty());
        QVERIFY(!Bridge.setValue("downloads.quality", QStringLiteral("low")).isEmpty());
        QVERIFY(!Bridge.setValue("downloads.wifi_only", QStringLiteral("yes")).isEmpty());
        QCOMPARE(Bridge.setValue("network.mobile_quality", QStringLiteral("low")), QString());
        QCOMPARE(Bridge.setValue("downloads.wifi_only", false), QString());
        QCOMPARE(Bridge.value("network.mobile_quality").toString(), QStringLiteral("low"));
        MobilePlatform& P = MobilePlatform::Instance();
        QVERIFY(P.simulate({{"reset", true}}));
        QCOMPARE(Bridge.setValue("mobile.haptics", false), QString());
        QVERIFY(!P.IsHapticsEnabled());
        QVERIFY(!P.haptic(QStringLiteral("confirm")));
        QCOMPARE(Bridge.setValue("mobile.haptics", true), QString());
        QVERIFY(P.IsHapticsEnabled());
        Settings Store;
        QVERIFY(Store.Load(Dir.filePath("settings.json").toStdWString()));
        QCOMPARE(Store.Get<bool>("downloads.wifi_only", true), false);
        QCOMPARE(Store.Get<std::string>("network.mobile_quality", ""), std::string("low"));
        // The first-run flow's flag (ADR-0329): off until finished, a bool only.
        QCOMPARE(Bridge.value("mobile.first_run_done").toBool(), false);
        QVERIFY(!Bridge.setValue("mobile.first_run_done", QStringLiteral("done")).isEmpty());
        QCOMPARE(Bridge.setValue("mobile.first_run_done", true), QString());
        QCOMPARE(Bridge.value("mobile.first_run_done").toBool(), true);
    }

    // ADR-0325: window flags are reference-counted by reason, shares are checked before the
    // system sees them, settings pages are a closed list, and reset releases everything.
    void MobilePlatformWindowFlagsSharesAndSettingsPages() {
        MobilePlatform& P = MobilePlatform::Instance();
        QVERIFY(P.simulate({{"reset", true}}));
        QSignalSpy Flags(&P, &MobilePlatform::windowFlagsChanged);
        QVERIFY(!P.IsKeepScreenOn());
        P.keepScreenOnFor(QStringLiteral("lyrics"), true);
        P.keepScreenOnFor(QStringLiteral("jam"), true);
        P.keepScreenOnFor(QStringLiteral("lyrics"), true); // the same reason twice counts once
        QVERIFY(P.IsKeepScreenOn());
        QCOMPARE(Flags.count(), 1);
        P.keepScreenOnFor(QStringLiteral("lyrics"), false);
        QVERIFY(P.IsKeepScreenOn()); // Jam still wants it
        P.keepScreenOnFor(QStringLiteral("jam"), false);
        QVERIFY(!P.IsKeepScreenOn());
        QCOMPARE(Flags.count(), 2);
        P.filterObscuredTouchesFor(QStringLiteral("confirm"), true);
        QVERIFY(P.IsObscuredTouchFilter());
        QVERIFY(P.simulate({{"reset", true}}));
        QVERIFY(!P.IsObscuredTouchFilter());

        QSignalSpy Shared(&P, &MobilePlatform::shared);
        QVERIFY(!P.shareText(QStringLiteral("   ")));
        QCOMPARE(Shared.count(), 0);
        QVERIFY(!P.shareText(QStringLiteral(" https://music.youtube.com/watch?v=x "))); // no share sheet on the desktop
        QCOMPARE(P.GetLastShare().value("kind").toString(), QStringLiteral("text"));
        QCOMPARE(P.GetLastShare().value("text").toString(), QStringLiteral("https://music.youtube.com/watch?v=x"));
        QCOMPARE(P.GetLastShare().value("shown").toBool(), false);
        QVERIFY(!P.shareText(QString(5000, QLatin1Char('a'))));
        QCOMPARE(P.GetLastShare().value("text").toString().size(), 4000);
        QTemporaryDir Dir;
        const QString Card = Dir.filePath("card.png");
        {
            QFile F(Card);
            QVERIFY(F.open(QIODevice::WriteOnly));
            F.write("png");
        }
        QVERIFY(!P.shareFile(QUrl(QStringLiteral("https://example.invalid/card.png")), QStringLiteral("image/png")));
        QVERIFY(!P.shareFile(QUrl::fromLocalFile(Card), QStringLiteral("text/html")));
        QVERIFY(!P.shareFile(QUrl::fromLocalFile(Card), QStringLiteral("image/svg+xml")));
        QVERIFY(!P.shareFile(QUrl::fromLocalFile(Dir.filePath("missing.png")), QStringLiteral("image/png")));
        QCOMPARE(Shared.count(), 2); // the refused files left no trace
        QVERIFY(!P.shareFile(QUrl::fromLocalFile(Card), QStringLiteral(" Image/PNG "), QStringLiteral("Lyrics")));
        QCOMPARE(P.GetLastShare().value("kind").toString(), QStringLiteral("file"));
        QCOMPARE(P.GetLastShare().value("file").toString(), Card);
        QCOMPARE(P.GetLastShare().value("mimeType").toString(), QStringLiteral("image/png"));
        QCOMPARE(Shared.count(), 3);

        QVERIFY(!P.openSystemSettings(QStringLiteral("developer"))); // not on the list
        QVERIFY(!P.openSystemSettings(QStringLiteral("battery")));   // on the list, no system on the desktop
        QVERIFY(!P.shareDiagnosticBundle()); // the phone's bundle (ADR-0323); the desktop has Help > Diagnostics
        QVERIFY(P.crashReports().isEmpty());
        QVERIFY(!P.IsBatteryOptimized());
        QVERIFY(P.IsNotificationsAllowed());
        QVERIFY(P.simulate({{"batteryOptimized", true}, {"notificationsAllowed", false}}));
        QVERIFY(P.IsBatteryOptimized());
        QVERIFY(!P.IsNotificationsAllowed());
        QVERIFY(P.simulate({{"reset", true}}));
        QVERIFY(!P.IsBatteryOptimized());
        QVERIFY(P.GetLastShare().isEmpty());
    }

    // v22 (ADR-0342): the five keys become the engine's network policy, at startup and live.
    void PhoneDataSettingsBecomeTheNetworkPolicy() {
        // Defaults: Wi-Fi Auto, mobile Normal, no mobile prefetch, downloads on Wi-Fi only.
        NetworkPolicySettings P = SettingsBridge::NetworkPolicyFrom("auto", "normal", false, true, "normal", true);
        QCOMPARE(P.UnmeteredQuality, AudioQuality::Auto);
        QCOMPARE(P.MeteredQuality, AudioQuality::Normal);
        QVERIFY(!P.bMeteredPrefetch);
        QVERIFY(P.bDownloadsUnmeteredOnly);
        QVERIFY(P.DownloadQuality == AudioQuality::Normal);
        // Mobile "auto" is "Same as on Wi-Fi"; "high" is an explicit High (not capped by Data Saver).
        QCOMPARE(SettingsBridge::NetworkPolicyFrom("low", "auto", false, true, "normal", true).MeteredQuality, AudioQuality::Low);
        QCOMPARE(SettingsBridge::NetworkPolicyFrom("auto", "high", true, false, "high", true).MeteredQuality, AudioQuality::High);
        P = SettingsBridge::NetworkPolicyFrom("normal", "low", true, false, "high", true);
        QCOMPARE(P.UnmeteredQuality, AudioQuality::Normal);
        QVERIFY(P.bMeteredPrefetch);
        QVERIFY(!P.bDownloadsUnmeteredOnly);
        QVERIFY(P.DownloadQuality == AudioQuality::High);
        // The desktop keeps downloading at the engine's Auto, as before v22.
        QVERIFY(!SettingsBridge::NetworkPolicyFrom("auto", "normal", false, true, "high", false).DownloadQuality.has_value());

        QTemporaryDir Dir;
        const std::filesystem::path File = Dir.filePath("settings.json").toStdWString();
        {
            SettingsBridge Bridge(File, nullptr);
            QCOMPARE(Bridge.setValue("network.mobile_quality", QStringLiteral("high")), QString());
            QCOMPARE(Bridge.setValue("network.mobile_prefetch", true), QString());
            QCOMPARE(Bridge.setValue("downloads.wifi_only", false), QString());
            QCOMPARE(Bridge.setValue("playback.quality", QStringLiteral("low")), QString());
        }
        Settings Saved;
        QVERIFY(Saved.Load(File));
        EngineOptions Options;
        SettingsBridge::ApplyToEngineOptions(Saved, Options);
        QCOMPARE(Options.Quality, AudioQuality::Low);
        QCOMPARE(Options.MeteredQuality, AudioQuality::High);
        QVERIFY(Options.bMeteredPrefetch);
        QVERIFY(!Options.bDownloadsUnmeteredOnly);
        QCOMPARE(Options.DownloadQuality.has_value(), SettingsBridge::IsPhoneBuild());
    }

    // ADR-0150 / ADR-0152: the motion and sidebar keys are allowlisted, validated and applied live.
    void SettingsMotionAndSidebarKeysApplyLive() {
        QTemporaryDir Dir;
        SettingsBridge Bridge(Dir.filePath("settings.json").toStdWString(), nullptr);
        QCOMPARE(Bridge.value("ui.sidebar.compact").toBool(), true); // compact is the default
        QCOMPARE(Bridge.value("ui.motion.speed").toString(), QStringLiteral("normal"));
        QVERIFY(!Bridge.setValue("ui.motion.speed", QStringLiteral("ludicrous")).isEmpty());
        QVERIFY(!Bridge.setValue("ui.sidebar.compact", QStringLiteral("yes")).isEmpty());
        QCOMPARE(Bridge.setValue("ui.motion.speed", QStringLiteral("fast")), QString());
        QCOMPARE(Theme::Instance().GetMotion().value("normal").toInt(), 120);
        QCOMPARE(Bridge.setValue("ui.motion.enabled", false), QString());
        QCOMPARE(Theme::Instance().GetMotion().value("normal").toInt(), 0);
        QCOMPARE(Bridge.setValue("ui.sidebar.compact", false), QString());
        // Persisted, and read back at the next start (ApplyToTheme).
        Settings Store;
        QVERIFY(Store.Load(Dir.filePath("settings.json").toStdWString()));
        QCOMPARE(Store.Get<bool>("ui.sidebar.compact", true), false);
        const auto Fresh = Theme::MakeStandalone();
        SettingsBridge::ApplyToTheme(Store, *Fresh);
        QVERIFY(!Fresh->IsAnimationsEnabled());
        QCOMPARE(Fresh->GetMotionScale(), 0.6);
        // Back to defaults for the other tests (Theme::Instance() is process-wide).
        QCOMPARE(Bridge.setValue("ui.motion.enabled", true), QString());
        QCOMPARE(Bridge.setValue("ui.motion.speed", QStringLiteral("normal")), QString());
        QCOMPARE(Theme::Instance().GetMotion().value("normal").toInt(), 200);
    }

    void ThemeManagerBuiltinsApplyAndPersist() {
        QTemporaryDir Dir;
        const std::filesystem::path Themes = Dir.filePath("themes").toStdWString();
        const std::filesystem::path SettingsFile = Dir.filePath("settings.json").toStdWString();
        const auto TOwner = Theme::MakeStandalone();
        Theme& T = *TOwner;
        {
            ThemeManager M(T, Themes, SettingsFile);
            QCOMPARE(M.GetThemes().size(), 5); // Default Dark, AMOLED, Nord, Catppuccin Mocha, Daylight
            QVERIFY(M.apply(QStringLiteral("builtin:nord")));
            QCOMPARE(T.GetAccent(), QColor("#88c0d0"));
            QCOMPARE(T.GetName(), QStringLiteral("Nord"));
            QVERIFY(!M.apply(QStringLiteral("builtin:../../etc")));
            QVERIFY(!M.remove(QStringLiteral("builtin:nord"))); // built-ins can't be deleted
        }
        const auto FreshOwner = Theme::MakeStandalone();
        Theme& Fresh = *FreshOwner;
        ThemeManager Restarted(Fresh, Themes, SettingsFile);
        Restarted.RestoreSaved();
        QCOMPARE(Restarted.GetCurrentId(), QStringLiteral("builtin:nord"));
        QCOMPARE(Fresh.GetAccent(), QColor("#88c0d0"));
    }

    void ThemeImportStoresOnlyValidatedTokens() {
        QTemporaryDir Dir;
        const std::filesystem::path Themes = Dir.filePath("themes").toStdWString();
        const auto TOwner = Theme::MakeStandalone();
        Theme& T = *TOwner;
        ThemeManager M(T, Themes, {});
        QFile Evil(Dir.filePath("evil.ytmtheme"));
        QVERIFY(Evil.open(QIODevice::WriteOnly));
        // A plain string literal: moc can't tokenise raw strings whose content contains )"
        Evil.write("{\"name\": \"../../Windows/System32/evil\", "
                   "\"colors\": {\"accent\": \"#123456\", \"textPrimary\": \"url(https://x/y)\"}, "
                   "\"script\": \"Qt.openUrlExternally('https://evil')\", \"fontFamily\": \"C:/fonts/bad.ttf\"}");
        Evil.close();
        const QString Id = M.importTheme(QUrl::fromLocalFile(Dir.filePath("evil.ytmtheme")));
        QCOMPARE(Id, QStringLiteral("user:windows-system32-evil")); // the name is slugged, never a path
        QCOMPARE(T.GetAccent(), QColor("#123456"));
        QCOMPARE(M.GetProblems().size(), 3); // textPrimary, script, fontFamily rejected and reported
        // What's on disk is the re-serialised, allowlisted theme only.
        QFile Stored(QString::fromStdWString((Themes / "windows-system32-evil.ytmtheme").wstring()));
        QVERIFY(Stored.open(QIODevice::ReadOnly));
        const QByteArray Saved = Stored.readAll();
        QVERIFY(!Saved.contains("script"));
        QVERIFY(!Saved.contains("url("));
        QVERIFY(!Saved.contains("bad.ttf"));
        Stored.close(); // Windows won't delete an open file
        QVERIFY(QDir(QString::fromStdWString(Themes.wstring())).entryList(QDir::Files).size() == 1); // nothing escaped the folder
        QCOMPARE(M.GetThemes().size(), 6);
        QVERIFY(M.remove(Id));
        QCOMPARE(M.GetThemes().size(), 5);
        QCOMPARE(M.GetCurrentId(), QStringLiteral("builtin:default")); // deleting the current theme falls back
    }

    void ThemeImportRefusesOversizedAndNonJsonFiles() {
        QTemporaryDir Dir;
        const auto TOwner = Theme::MakeStandalone();
        Theme& T = *TOwner;
        ThemeManager M(T, Dir.filePath("themes").toStdWString(), {});
        QFile Big(Dir.filePath("big.ytmtheme"));
        QVERIFY(Big.open(QIODevice::WriteOnly));
        Big.write(QByteArray(70 * 1024, ' ') + "{}");
        Big.close();
        QVERIFY(M.importTheme(QUrl::fromLocalFile(Dir.filePath("big.ytmtheme"))).isEmpty());
        QFile Junk(Dir.filePath("junk.ytmtheme"));
        QVERIFY(Junk.open(QIODevice::WriteOnly));
        Junk.write("<theme/>");
        Junk.close();
        QVERIFY(M.importTheme(QUrl::fromLocalFile(Dir.filePath("junk.ytmtheme"))).isEmpty());
        QVERIFY(M.importTheme(QUrl(QStringLiteral("https://example.com/x.ytmtheme"))).isEmpty()); // no remote imports
        QCOMPARE(ThemeManager::Slug(QStringLiteral("  My Theme!!  ")), QStringLiteral("my-theme"));
        QCOMPARE(ThemeManager::Slug(QStringLiteral("...")), QStringLiteral("theme"));
        // The 40th character was a separator: the stem ended in '-', failed Slug(Stem) == Stem,
        // and the saved theme was never listed or applied.
        const QString Long = ThemeManager::Slug(QStringLiteral("Midnight ambient for long coding nights 2"));
        QCOMPARE(Long, QStringLiteral("midnight-ambient-for-long-coding-nights"));
        QCOMPARE(ThemeManager::Slug(Long), Long);
    }

    void HighContrastReplacesEveryColourToken() {
        // ADR-0057: a contrast theme replaces the palette entirely. visualizerAcrylic had no
        // entry, so the theme's translucent tint stayed under system-coloured text.
        const QMap<QString, QColor> Palette = HighContrastPalette();
        for (const QString& Token : Theme::ColourTokens()) {
            QVERIFY2(Palette.contains(Token), qPrintable(Token));
        }
        QCOMPARE(Palette.size(), Theme::ColourTokens().size());
        QCOMPARE(Palette.value(QStringLiteral("visualizerAcrylic")).alpha(), 255);
    }

    void ThemeLiveEditValidates() {
        QTemporaryDir Dir;
        const auto TOwner = Theme::MakeStandalone();
        Theme& T = *TOwner;
        ThemeManager M(T, Dir.filePath("themes").toStdWString(), {});
        QVERIFY(M.setColor(QStringLiteral("accent"), QStringLiteral("#00ff00")));
        QCOMPARE(T.GetAccent(), QColor("#00ff00"));
        QCOMPARE(M.GetCurrentId(), QStringLiteral("edited"));
        QVERIFY(!M.setColor(QStringLiteral("accent"), QStringLiteral("green")));
        QVERIFY(!M.setColor(QStringLiteral("notAToken"), QStringLiteral("#000")));
        QCOMPARE(T.GetAccent(), QColor("#00ff00")); // rejected edits change nothing
        const QString Saved = M.saveAs(QStringLiteral("Green"));
        QCOMPARE(Saved, QStringLiteral("user:green"));
        QCOMPARE(M.colorOf(QStringLiteral("accent")), QStringLiteral("#00ff00"));
    }

    // --- Skins (6.7) ---
    static void WriteFile(const QString& Path, const QByteArray& Text) {
        QDir().mkpath(QFileInfo(Path).absolutePath());
        QFile F(Path);
        QVERIFY(F.open(QIODevice::WriteOnly | QIODevice::Truncate));
        F.write(Text);
    }

    void SkinManifestsAreValidatedAgainstTheAllowlist() {
        QTemporaryDir Dir;
        const QString Skins = Dir.filePath("skins");
        WriteFile(Skins + "/compact/skin.json", "{\"name\": \"Compact\", \"version\": \"1.0\", \"overrides\": [\"PlayerBar\"]}");
        WriteFile(Skins + "/compact/PlayerBar.qml", "import QtQuick\nItem {}\n");
        WriteFile(Skins + "/evil/skin.json", "{\"name\": \"Evil\", \"overrides\": [\"../../Main\", \"TitleBar\", \"Sidebar\"]}");
        WriteFile(Skins + "/missing/skin.json", "{\"overrides\": [\"Sidebar\"]}"); // Sidebar.qml not shipped
        WriteFile(Skins + "/Bad Name/skin.json", "{}");
        SkinManager M(Skins.toStdWString(), {});
        QMap<QString, QVariantMap> ById;
        for (const QVariant& V : M.GetSkins()) {
            ById.insert(V.toMap().value("id").toString(), V.toMap());
        }
        QVERIFY(ById["compact"].value("valid").toBool());
        QVERIFY(!ById["evil"].value("valid").toBool());           // nothing allowlisted and present
        QCOMPARE(ById["evil"].value("problems").toStringList().size(), 3);
        QVERIFY(!ById["missing"].value("valid").toBool());
        QVERIFY(!ById["Bad Name"].value("valid").toBool());       // not a valid folder id
        QVERIFY(!SkinManager::IsValidId(QStringLiteral("../x")));
        QVERIFY(!M.activate(QStringLiteral("evil")));
    }

    void SkinRunsOnlyAfterTrustAndFallsBackToBuiltins() {
        QTemporaryDir Dir;
        const QString Skins = Dir.filePath("skins");
        const std::filesystem::path SettingsFile = Dir.filePath("settings.json").toStdWString();
        WriteFile(Skins + "/compact/skin.json", "{\"name\": \"Compact\", \"overrides\": [\"PlayerBar\"]}");
        WriteFile(Skins + "/compact/PlayerBar.qml", "import QtQuick\nItem {}\n");
        SkinManager M(Skins.toStdWString(), SettingsFile);
        QSignalSpy Consent(&M, &SkinManager::consentNeeded);
        QVERIFY(!M.activate(QStringLiteral("compact"))); // not trusted yet: nothing runs
        QCOMPARE(Consent.count(), 1);
        QCOMPARE(M.GetActiveId(), QString());
        QCOMPARE(M.componentUrl(QStringLiteral("PlayerBar")), QUrl(QStringLiteral("qrc:/qt/qml/YtmDesktop/qml/shell/PlayerBar.qml")));
        QVERIFY(M.trust(QStringLiteral("compact")));
        QCOMPARE(M.GetActiveId(), QStringLiteral("compact"));
        QVERIFY(M.componentUrl(QStringLiteral("PlayerBar")).isLocalFile());
        QCOMPARE(M.componentUrl(QStringLiteral("Sidebar")).scheme(), QStringLiteral("qrc")); // not overridden
        QVERIFY(M.componentUrl(QStringLiteral("Main")).isEmpty());                        // never overridable
        // Trust and the active skin survive a restart.
        SkinManager Again(Skins.toStdWString(), SettingsFile);
        Again.RestoreSaved();
        QCOMPARE(Again.GetActiveId(), QStringLiteral("compact"));
        M.deactivate();
        QCOMPARE(M.componentUrl(QStringLiteral("PlayerBar")).scheme(), QStringLiteral("qrc"));
    }

    void EditingTheActiveSkinHotReloads() {
        QTemporaryDir Dir;
        const QString Skins = Dir.filePath("skins");
        WriteFile(Skins + "/live/skin.json", "{\"name\": \"Live\", \"overrides\": [\"PlayerBar\"]}");
        WriteFile(Skins + "/live/PlayerBar.qml", "import QtQuick\nItem {}\n");
        SkinManager M(Skins.toStdWString(), {});
        M.SetDevMode(true); // live reload of changed content is a developer-mode feature (M6)
        QVERIFY(M.trust(QStringLiteral("live")));
        const int Before = M.GetRevision();
        const QUrl FirstUrl = M.componentUrl(QStringLiteral("PlayerBar"));
        QSignalSpy Reloaded(&M, &SkinManager::reloaded);
        WriteFile(Skins + "/live/PlayerBar.qml", "import QtQuick\nRectangle { color: \"red\" }\n");
        QTRY_VERIFY_WITH_TIMEOUT(Reloaded.count() >= 1, 5000);
        QVERIFY(M.GetRevision() > Before);
        QVERIFY(M.componentUrl(QStringLiteral("PlayerBar")) != FirstUrl); // new URL: Loaders re-create
        QTest::qWait(400);
        QCOMPARE(Reloaded.count(), 1); // one save = one reload, however many notifications
    }

    void QmlHasNoNetwork() {
        OfflineQmlNetworkFactory Factory;
        std::unique_ptr<QNetworkAccessManager> Nam(Factory.create(nullptr));
        for (const char* Url : {"https://example.com/steal?c=1", "http://127.0.0.1:8080/", "ftp://example.com/x", "file:///C:/Windows/win.ini"}) {
            QNetworkReply* Reply = Nam->get(QNetworkRequest(QUrl(QString::fromLatin1(Url))));
            QTRY_VERIFY_WITH_TIMEOUT(Reply->isFinished(), 5000);
            QVERIFY2(Reply->error() != QNetworkReply::NoError, Url);
            QVERIFY(Reply->readAll().isEmpty());
            Reply->deleteLater();
        }
    }

    // --- M6 security pass ---
    void EveryQmlTextIsPlainText() {
        // A QML Text defaults to AutoText: a title like <img src="file://host/x"> would render as
        // styled text and make Windows fetch a UNC path (NTLM hash leak). Every Text must say
        // what it is; this fails the build's tests if a new one forgets.
        QDirIterator It(QStringLiteral(YTM_APP_QML_DIR), {QStringLiteral("*.qml")}, QDir::Files, QDirIterator::Subdirectories);
        const QRegularExpression TextElement(QStringLiteral("(^|[^A-Za-z.])Text \\{"));
        int Files = 0;
        while (It.hasNext()) {
            const QString Path = It.next();
            QFile F(Path);
            QVERIFY(F.open(QIODevice::ReadOnly));
            const QString Source = QString::fromUtf8(F.readAll());
            const qsizetype Texts = Source.count(TextElement);
            const qsizetype Formats = Source.count(QStringLiteral("textFormat:"));
            QVERIFY2(Formats >= Texts, qPrintable(Path + QStringLiteral(": a Text without textFormat")));
            ++Files;
        }
        QVERIFY(Files > 20);
    }

    // ADR-0150: every animation reads a Theme.motion token, so the speed setting and "off"
    // reach it. A literal duration (`duration: 300`, `duration: 4 * 100`) fails this.
    void EveryQmlAnimationDurationIsAThemeToken() {
        QDirIterator It(QStringLiteral(YTM_APP_QML_DIR), {QStringLiteral("*.qml")}, QDir::Files, QDirIterator::Subdirectories);
        const QRegularExpression Literal(QStringLiteral("\\bduration:\\s*[0-9(]"));
        const QRegularExpression Duration(QStringLiteral("\\bduration:\\s*([^;\\n}]*)"));
        int Durations = 0;
        int MobileFiles = 0;
        while (It.hasNext()) {
            const QString Path = It.next();
            MobileFiles += Path.contains(QStringLiteral("/mobile/")) ? 1 : 0;
            QFile F(Path);
            QVERIFY(F.open(QIODevice::ReadOnly));
            const QString Source = QString::fromUtf8(F.readAll());
            QVERIFY2(!Literal.match(Source).hasMatch(), qPrintable(Path + QStringLiteral(": a literal animation duration")));
            for (auto M = Duration.globalMatch(Source); M.hasNext();) {
                const QString Expr = M.next().captured(1);
                // A token, or a property that is itself bound to one (checked where it's declared).
                QVERIFY2(Expr.contains(QStringLiteral("Theme.motion")) || Expr.contains(QStringLiteral("root.")) || Expr.contains(QStringLiteral("control.")),
                         qPrintable(Path + QStringLiteral(": duration not from Theme.motion: ") + Expr));
                ++Durations;
            }
        }
        QVERIFY(Durations > 30);
        QVERIFY2(MobileFiles >= 30, "the phone UI (qml/mobile, 14.5.1) is covered by the rule too");
    }

    void UrlInterceptorBlocksUncRemoteAndOutsideFiles() {
        const SafeUrlInterceptor Guard({QStringLiteral("C:/Program Files/App"), QStringLiteral("C:/Users/u/AppData/Roaming/app/skins")});
        QVERIFY(Guard.IsAllowed(QUrl(QStringLiteral("qrc:/qt/qml/YtmDesktop/qml/Main.qml"))));
        QVERIFY(Guard.IsAllowed(QUrl(QStringLiteral("image://thumb/226/https%3A%2F%2Fi.ytimg.com%2Fx.jpg"))));
        QVERIFY(Guard.IsAllowed(QUrl::fromLocalFile(QStringLiteral("C:/Users/u/AppData/Roaming/app/skins/compact/Sidebar.qml"))));
        QVERIFY(Guard.IsAllowed(QUrl::fromLocalFile(QStringLiteral("C:/Program Files/App/qml/QtQuick/qmldir"))));
        QVERIFY(!Guard.IsAllowed(QUrl(QStringLiteral("file://1.2.3.4/share/x.png"))));        // UNC: NTLM leak
        QVERIFY(!Guard.IsAllowed(QUrl(QStringLiteral("file://attacker.example@SSL/DavWWWRoot/x")))); // WebDAV
        QVERIFY(!Guard.IsAllowed(QUrl::fromLocalFile(QStringLiteral("//server/share/x.png"))));
        QVERIFY(!Guard.IsAllowed(QUrl(QStringLiteral("https://example.com/x.png"))));
        QVERIFY(!Guard.IsAllowed(QUrl(QStringLiteral("http://127.0.0.1/x"))));
        QVERIFY(!Guard.IsAllowed(QUrl::fromLocalFile(QStringLiteral("C:/Windows/win.ini"))));
        QVERIFY(!Guard.IsAllowed(QUrl::fromLocalFile(QStringLiteral("C:/Users/u/AppData/Roaming/app/skins/../cookies.bin")))); // .. cleaned first
        QVERIFY(!Guard.IsAllowed(QUrl::fromLocalFile(QStringLiteral("C:/Program Files/AppEvil/x.qml"))));                     // prefix trick
    }

    // --- M6: skins can't load native code, consent is bound to content ---
    static QByteArray Encoded(const QImage& Image, const char* Format) {
        QByteArray Bytes;
        QBuffer Out(&Bytes);
        Out.open(QIODevice::WriteOnly);
        Image.save(&Out, Format);
        return Bytes;
    }

    static void WriteSkin(const QString& Dir, const QByteArray& Body = "import QtQuick\nItem {}\n") {
        WriteFile(Dir + "/skin.json", "{\"name\": \"S\", \"overrides\": [\"PlayerBar\"]}");
        WriteFile(Dir + "/PlayerBar.qml", Body);
    }

    void QmldirNativeDirectivesAreDetected() {
        QVERIFY(SkinManager::QmldirLoadsNativeCode("module Evil\nplugin evil\n"));
        QVERIFY(SkinManager::QmldirLoadsNativeCode("module Evil\n   optional    plugin  evil ../..\n"));
        QVERIFY(SkinManager::QmldirLoadsNativeCode("classname EvilPlugin\n"));
        QVERIFY(SkinManager::QmldirLoadsNativeCode("linktarget Evil\n"));
        QVERIFY(SkinManager::QmldirLoadsNativeCode("prefer file:///C:/elsewhere/\n"));
        QVERIFY(SkinManager::QmldirLoadsNativeCode("\tPLUGIN evil\r\n")); // stricter than Qt: any case, CRLF
        QVERIFY(!SkinManager::QmldirLoadsNativeCode("module Fine\nBadge 1.0 Badge.qml\n# plugin in a comment\noptional import QtQuick\n"));
    }

    void SkinsWithNativeCodeAreRefused() {
        QTemporaryDir Dir;
        const QString Skins = Dir.filePath("skins");
        WriteSkin(Skins + "/clean");
        WriteFile(Skins + "/clean/qmldir", "module Clean\nBadge 1.0 Badge.qml\n");
        WriteFile(Skins + "/clean/art/cover.png", Encoded(QImage(4, 4, QImage::Format_RGB32), "PNG"));
        WriteSkin(Skins + "/plugin");
        WriteFile(Skins + "/plugin/qmldir", "module Evil\nplugin evil\n");
        WriteSkin(Skins + "/nested");
        WriteFile(Skins + "/nested/deep/er/qmldir", "module Evil\nclassname EvilPlugin\n"); // any qmldir under the skin
        WriteSkin(Skins + "/optional");
        WriteFile(Skins + "/optional/QMLDIR", "optional plugin evil\n"); // NTFS is case-insensitive
        WriteSkin(Skins + "/dll");
        WriteFile(Skins + "/dll/evil.dll", "not even a real dll");
        WriteSkin(Skins + "/renamed");
        WriteFile(Skins + "/renamed/notes.txt", QByteArray("MZ\x90\x00", 4) + QByteArray(60, '\0')); // a PE header by any name
        WriteSkin(Skins + "/pyd");
        WriteFile(Skins + "/pyd/x.PYD", "x");
        SkinManager M(Skins.toStdWString(), Dir.filePath("settings.json").toStdWString());
        QMap<QString, QVariantMap> ById;
        for (const QVariant& V : M.GetSkins()) {
            ById.insert(V.toMap().value("id").toString(), V.toMap());
        }
        QVERIFY2(ById["clean"].value("valid").toBool(), qPrintable(ById["clean"].value("problems").toStringList().join("; ")));
        for (const char* Bad : {"plugin", "nested", "optional", "dll", "renamed", "pyd"}) {
            QVERIFY2(!ById[Bad].value("valid").toBool(), Bad);
            QVERIFY2(ById[Bad].value("problems").toStringList().join(" ").contains("native"), Bad);
            QVERIFY2(!M.trust(QString::fromLatin1(Bad)), Bad); // consent can't override it
        }
        QCOMPARE(M.GetActiveId(), QString());
    }

    // V-01 (visualizer pass): a skin can't ship compiled shader bytecode for the GPU driver, and
    // the visualizer background is an overridable component that resolves to the built-in file.
    void SkinsCantBringShadersAndCanOverrideTheVisualizer() {
        QTemporaryDir Dir;
        const QString Skins = Dir.filePath("skins");
        WriteSkin(Skins + "/shader");
        WriteFile(Skins + "/shader/fx/glow.QSB", "QSB bytes");
        SkinManager M(Skins.toStdWString(), Dir.filePath("settings.json").toStdWString());
        bool bFound = false;
        for (const QVariant& V : M.GetSkins()) {
            const QVariantMap Skin = V.toMap();
            if (Skin.value("id").toString() == QLatin1String("shader")) {
                bFound = true;
                QVERIFY(!Skin.value("valid").toBool());
                QVERIFY(Skin.value("problems").toStringList().join(" ").contains("compiled shader"));
            }
        }
        QVERIFY(bFound);
        QVERIFY(!M.trust(QStringLiteral("shader")));
        QVERIFY(SkinManager::OverridableComponents().contains(QStringLiteral("VisualizerBackground")));
        QCOMPARE(M.componentUrl(QStringLiteral("VisualizerBackground")), QUrl(QStringLiteral("qrc:/qt/qml/YtmDesktop/qml/visualizer/VisualizerBackground.qml")));
    }

    void SkinLoadsAreConfinedToTheActiveSkin() {
        QTemporaryDir Dir;
        const QString Skins = QDir::cleanPath(Dir.filePath("skins"));
        WriteSkin(Skins + "/good");
        WriteFile(Skins + "/other/qmldir", "plugin evil\n");
        WriteFile(Skins + "/other/Helper.qml", "import QtQuick\nItem {}\n");
        SafeUrlInterceptor Guard({QStringLiteral("C:/Program Files/App")}, Skins);
        SkinManager M(Skins.toStdWString(), {});
        M.SetUrlInterceptor(&Guard);
        const QUrl GoodFile = QUrl::fromLocalFile(Skins + "/good/PlayerBar.qml");
        QVERIFY(!Guard.IsAllowed(GoodFile)); // no active skin: nothing under the skins folder loads
        QVERIFY(M.trust(QStringLiteral("good")));
        QVERIFY(Guard.IsAllowed(GoodFile));
        QVERIFY(!Guard.IsAllowed(QUrl::fromLocalFile(Skins + "/other/Helper.qml")));                          // import "../other"
        QVERIFY(!Guard.IsAllowed(QUrl::fromLocalFile(Skins + "/good/../other/qmldir"), SafeUrlInterceptor::QmldirFile));
        QVERIFY(!Guard.IsAllowed(QUrl::fromLocalFile(Skins + "/good/PlayerBar.qml:payload")));               // NTFS stream
        // A plugin qmldir dropped into the active skin after activation is refused at load time.
        WriteFile(Skins + "/good/qmldir", "module Good\nplugin evil\n");
        QVERIFY(!Guard.IsAllowed(QUrl::fromLocalFile(Skins + "/good/qmldir"), SafeUrlInterceptor::QmldirFile));
        M.deactivate();
        QVERIFY(!Guard.IsAllowed(GoodFile));
    }

    void QmlEngineImportsOnlyFromResourcesAndTheAppFolder() {
        QTemporaryDir Elsewhere;
        QQmlEngine Engine;
        Engine.addImportPath(Elsewhere.path());
        Engine.addPluginPath(Elsewhere.path());
        const QString AppDir = QCoreApplication::applicationDirPath();
        qInfo() << "default import paths:" << Engine.importPathList() << "plugin paths:" << Engine.pluginPathList();
        SkinManager::HardenEngine(Engine, AppDir);
        const QStringList Imports = Engine.importPathList();
        QVERIFY(!Imports.isEmpty());
        for (const QString& Path : Imports) {
            const bool bResource = Path.startsWith(QStringLiteral("qrc:")) || Path.startsWith(QLatin1Char(':'));
            QVERIFY2(bResource || QDir::cleanPath(Path).startsWith(QDir::cleanPath(AppDir), Qt::CaseInsensitive), qPrintable(Path));
        }
        QVERIFY(Imports.contains(QStringLiteral("qrc:/qt/qml")));
        QCOMPARE(Engine.pluginPathList(), QStringList{QStringLiteral(".")});
    }

    void SkinConsentIsBoundToItsContent() {
        QTemporaryDir Dir;
        const QString Skins = Dir.filePath("skins");
        const std::filesystem::path SettingsFile = Dir.filePath("settings.json").toStdWString();
        WriteSkin(Skins + "/compact");
        {
            SkinManager M(Skins.toStdWString(), SettingsFile);
            QVERIFY(M.trust(QStringLiteral("compact")));
        }
        {
            SkinManager Same(Skins.toStdWString(), SettingsFile);
            Same.RestoreSaved();
            QCOMPARE(Same.GetActiveId(), QStringLiteral("compact")); // unchanged: still consented
        }
        // Swap the code after consent (app closed): nothing runs until the user agrees again.
        WriteFile(Skins + "/compact/PlayerBar.qml", "import QtQuick\nItem { Component.onCompleted: EngineBridge.signOut() }\n");
        SkinManager After(Skins.toStdWString(), SettingsFile);
        After.RestoreSaved();
        QCOMPARE(After.GetActiveId(), QString());
        QSignalSpy Consent(&After, &SkinManager::consentNeeded);
        QVERIFY(!After.activate(QStringLiteral("compact")));
        QCOMPARE(Consent.count(), 1);
        QVERIFY(After.GetSkins().front().toMap().value("changed").toBool());
        // An added file counts as a change too.
        WriteFile(Skins + "/compact/extra.js", "var x = 1\n");
        QVERIFY(!After.trust(QStringLiteral("compact"))); // changed while the prompt was open: ask again
        QCOMPARE(Consent.count(), 2);
        QVERIFY(After.trust(QStringLiteral("compact"))); // accepted for what's there now
        QCOMPARE(After.GetActiveId(), QStringLiteral("compact"));
        // The digest is what's stored, and pre-M6 name-only trust is gone.
        Settings Store;
        QVERIFY(Store.Load(SettingsFile));
        const auto Stored = Store.Get<std::map<std::string, std::string>>("ui.skins.consent", {});
        QCOMPARE(Stored.at("compact").size(), std::size_t{64});
        QVERIFY(Store.Get<std::vector<std::string>>("ui.skins.trusted", {"x"}).empty());
    }

    void LegacyNameOnlyTrustIsNotConsent() {
        QTemporaryDir Dir;
        const QString Skins = Dir.filePath("skins");
        const QString SettingsPath = Dir.filePath("settings.json");
        WriteSkin(Skins + "/compact");
        WriteFile(SettingsPath, "{\"schema_version\": 1, \"ui\": {\"skin\": \"compact\", \"skins\": {\"trusted\": [\"compact\"]}}}");
        SkinManager M(Skins.toStdWString(), SettingsPath.toStdWString());
        M.RestoreSaved();
        QCOMPARE(M.GetActiveId(), QString());
    }

    void ChangingAnActiveSkinOutsideDevModeAsksAgain() {
        QTemporaryDir Dir;
        const QString Skins = Dir.filePath("skins");
        WriteSkin(Skins + "/live");
        WriteFile(Skins + "/live/parts/Helper.qml", "import QtQuick\nItem {}\n");
        SkinManager M(Skins.toStdWString(), {});
        QVERIFY(!M.IsDevMode());
        QVERIFY(M.trust(QStringLiteral("live")));
        QSignalSpy Consent(&M, &SkinManager::consentNeeded);
        QSignalSpy Reloaded(&M, &SkinManager::reloaded);
        WriteFile(Skins + "/live/parts/Helper.qml", "import QtQuick\nItem { Component.onCompleted: EngineBridge.signOut() }\n"); // a subfolder file
        QTRY_VERIFY_WITH_TIMEOUT(Consent.count() >= 1, 5000);
        QCOMPARE(M.GetActiveId(), QString()); // back to the built-in look
        QCOMPARE(Reloaded.count(), 0);       // the new code never ran
        QCOMPARE(M.componentUrl(QStringLiteral("PlayerBar")).scheme(), QStringLiteral("qrc"));
    }

    // --- Migration (ADR-0191 to ADR-0195) ---
    void MigrationSnapshotReachesQmlWithoutSecrets() {
        MigrationSnapshot S;
        S.bSpotifyConnected = true;
        S.SpotifyName = "<b>Alex</b>";
        S.Source.Origin = SourceOrigin::SpotifyApi;
        S.Source.Liked = 4812;
        S.Source.Playlists.push_back({"Road trip", 120, 120, true, true, "a00000000000000000000p"});
        S.Phase = MigrationPhase::Review;
        S.Counts.Songs = 10;
        S.Counts.Matched = 8;
        SyncPairView P;
        P.Id = "liked";
        P.Name = "Liked Songs";
        P.Status = "needs_confirmation";
        P.PendingRemoves = 1;
        P.Pending.push_back({SyncOp::RemoveFromSpotify, "a00000000000000000000s", "aaaaaaaaaaa", "", "Song", "Artist"});
        S.Pairs.push_back(P);
        const QVariantMap V = MigrationBridge::SnapshotToVariant(S);
        QCOMPARE(V.value("spotifyName").toString(), QStringLiteral("<b>Alex</b>"));
        QCOMPARE(V.value("phase").toString(), QStringLiteral("review"));
        QCOMPARE(V.value("source").toMap().value("origin").toString(), QStringLiteral("api"));
        QCOMPARE(V.value("source").toMap().value("playlists").toList().size(), 1);
        QCOMPARE(V.value("counts").toMap().value("matched").toInt(), 8);
        const QVariantMap Pair = V.value("pairs").toList().first().toMap();
        QCOMPARE(Pair.value("status").toString(), QStringLiteral("needs_confirmation"));
        QCOMPARE(Pair.value("pending").toList().first().toMap().value("op").toString(), QStringLiteral("remove_spotify"));
        const QString All = QString::fromUtf8(QJsonDocument::fromVariant(V).toJson());
        QVERIFY(!All.contains(QStringLiteral("token"), Qt::CaseInsensitive));
        QVERIFY(!All.contains(QStringLiteral("verifier"), Qt::CaseInsensitive));

        QVERIFY(MigrationBridge::isValidClientId(QStringLiteral("0123456789abcdef0123456789abcdef")));
        QVERIFY(!MigrationBridge::isValidClientId(QStringLiteral("0123456789ABCDEF0123456789ABCDEF")));
        QVERIFY(MigrationBridge::IsAuthorizeUrl(QUrl(QStringLiteral("https://accounts.spotify.com/authorize?client_id=x"))));
        QVERIFY(!MigrationBridge::IsAuthorizeUrl(QUrl(QStringLiteral("https://accounts.spotify.com.evil.example/authorize"))));
        QVERIFY(!MigrationBridge::IsAuthorizeUrl(QUrl(QStringLiteral("http://accounts.spotify.com/authorize"))));
        QVERIFY(!MigrationBridge::IsAuthorizeUrl(QUrl(QStringLiteral("https://accounts.spotify.com/logout"))));

        MigrationBridge NoEngine(nullptr);
        QVERIFY(!NoEngine.IsAvailable());
        NoEngine.connectSpotify();
        QVERIFY(!NoEngine.GetMessage().isEmpty());
    }

    // --- M6: Qt.openUrlExternally can't reach arbitrary protocol handlers ---
    void ExternalUrlsAreAllowlisted() {
        for (const char* Ok : {"https://music.youtube.com/watch?v=abc", "https://www.youtube.com/", "https://youtube.com/channel/x",
                               "https://github.com/UnsignedCoder/unrecorded", "https://github.com/UnsignedCoder/unrecorded/releases/tag/v1.0.0",
                               "https://MUSIC.youtube.com:443/x", "https://accounts.spotify.com/authorize?client_id=x&state=y",
                               "https://developer.spotify.com/dashboard", "https://www.spotify.com/account/privacy/"}) {
            QVERIFY2(ExternalUrlGuard::IsAllowedWebUrl(QUrl(QString::fromLatin1(Ok))), Ok);
        }
        for (const char* Bad : {"http://music.youtube.com/", "https://music.youtube.com.evil.example/", "https://evil.example/music.youtube.com",
                                "https://user:pw@music.youtube.com/", "https://music.youtube.com:8443/", "https://github.com/attacker/repo",
                                "https://github.com/UnsignedCoder/unrecorded-evil", "ms-msdt:/id PCWDiagnostic /skip force /param x",
                                "search-ms:query=x&crumb=location:\\\\attacker.example\\share", "file://attacker.example/share/x.exe",
                                "file:///C:/Windows/System32/calc.exe", "C:/Windows/System32/calc.exe", "ms-officecmd:{}",
                                "ms-appinstaller:?source=https://evil.example/x.appx", "javascript:alert(1)", "calc.exe",
                                "https://accounts.spotify.com/login", "https://developer.spotify.com/dashboard?x=1", "https://open.spotify.com/",
                                "https://evil.spotify.com/authorize", "https://www.spotify.com/account/overview/"}) {
            QVERIFY2(!ExternalUrlGuard::IsAllowedWebUrl(QUrl(QString::fromLatin1(Bad))), Bad);
        }
        QTemporaryDir Dir;
        ExternalUrlGuard Guard;
        Guard.AllowLocalFolder(Dir.path());
        WriteFile(Dir.filePath("run.exe.txt"), "x");
        QVERIFY(Guard.IsAllowed(QUrl::fromLocalFile(Dir.path())));                    // "Open skins folder"
        QVERIFY(!Guard.IsAllowed(QUrl::fromLocalFile(Dir.filePath("run.exe.txt"))));  // a file in it would be run
        QVERIFY(!Guard.IsAllowed(QUrl::fromLocalFile(Dir.filePath(".."))));
    }

    void OpenUrlExternallyGoesThroughTheGuard() {
        // Guiless test app: even if a handler were missing, Qt has no platform to launch with.
        ExternalUrlGuard Guard;
        const QStringList Schemes = ExternalUrlGuard::SchemesToGuard();
        for (const char* Must : {"", "c", "z", "file", "http", "https", "ms-msdt", "search-ms", "ms-officecmd", "ms-appinstaller"}) {
            QVERIFY2(Schemes.contains(QString::fromLatin1(Must)), Must);
        }
        QVERIFY(Guard.Install() == Schemes.size());
        QSignalSpy Blocked(&Guard, &ExternalUrlGuard::blocked);
        for (const char* Bad : {"ms-msdt:/id PCWDiagnostic", "search-ms:query=x", "file://1.2.3.4/share/x.exe", "C:/Windows/System32/calc.exe",
                                "https://evil.example/", "mailto:x@example.com"}) {
            QVERIFY2(QDesktopServices::openUrl(QUrl(QString::fromLatin1(Bad))), Bad); // true = a handler took it
        }
        QCOMPARE(Blocked.count(), 6);
        QCOMPARE(Guard.GetBlockedCount(), 6);
    }

    /**
     * ADR-0210: startup installs the fixed schemes at once and the registry's from a worker
     * before the shell exists; installing in two steps guards the same set, each scheme once.
     */
    void UrlGuardInstallsInTwoStepsWithoutDuplicates() {
        ExternalUrlGuard Guard;
        const QStringList Base = ExternalUrlGuard::BaseSchemes();
        for (const char* Must : {"", "c", "file", "http", "https", "ms-msdt", "search-ms", "ms-appinstaller"}) {
            QVERIFY2(Base.contains(QString::fromLatin1(Must)), Must); // the abused ones never wait for the registry
        }
        QCOMPARE(Guard.Install(Base), static_cast<int>(Base.size()));
        QCOMPARE(Guard.Install(Base), static_cast<int>(Base.size())); // again: nothing new
        QStringList Registered;
        std::thread Worker([&Registered] { Registered = ExternalUrlGuard::RegisteredSchemes(); });
        Worker.join();
        const int All = Guard.Install(Registered);
        QCOMPARE(All, static_cast<int>(ExternalUrlGuard::SchemesToGuard().size()));
        QSignalSpy Blocked(&Guard, &ExternalUrlGuard::blocked);
        QVERIFY(QDesktopServices::openUrl(QUrl(QStringLiteral("ms-msdt:/id PCWDiagnostic"))));
        QCOMPARE(Blocked.count(), 1);
    }

    // --- M6: only jpeg/png/webp decoders see network bytes ---
    void ArtworkDecoderTakesOnlyJpegPngWebp() {
        QImage Small(32, 32, QImage::Format_RGB32);
        Small.fill(Qt::green);
        QCOMPARE(SniffArtworkFormat(Encoded(Small, "PNG")), QByteArray("png"));
        QVERIFY(!DecodeImage(Encoded(Small, "PNG"), {}).isNull());
        if (QImageReader::supportedImageFormats().contains("jpeg")) {
            QCOMPARE(SniffArtworkFormat(Encoded(Small, "JPG")), QByteArray("jpeg"));
            QVERIFY(!DecodeImage(Encoded(Small, "JPG"), {}).isNull());
        }
        if (QImageReader::supportedImageFormats().contains("webp")) {
            QCOMPARE(SniffArtworkFormat(Encoded(Small, "WEBP")), QByteArray("webp"));
            QVERIFY(!DecodeImage(Encoded(Small, "WEBP"), {}).isNull());
        }
        // Formats Qt itself decodes (built in) but artwork never is: refused before any decoder runs.
        for (const char* Other : {"BMP", "PPM", "XPM", "XBM"}) {
            const QByteArray Bytes = Encoded(Small, Other);
            QVERIFY2(!Bytes.isEmpty(), Other);
            QVERIFY2(SniffArtworkFormat(Bytes).isEmpty(), Other);
            QVERIFY2(DecodeImage(Bytes, {}).isNull(), Other);
        }
        QVERIFY(DecodeImage("GIF89a\x01\x00\x01\x00", {}).isNull());
        QVERIFY(DecodeImage("<svg xmlns=\"http://www.w3.org/2000/svg\"/>", {}).isNull());
        QVERIFY(DecodeImage(QByteArray("II*\x00", 4) + QByteArray(64, '\0'), {}).isNull()); // TIFF
        QVERIFY(DecodeImage(QByteArray("\x89PNG\r\n\x1a\n", 8) + QByteArray(64, 'x'), {}).isNull()); // png magic, garbage body
    }

    void DeployedRuntimeHasNoRiskyPluginsOrAbsoluteQtConf() {
        const QDir App(QCoreApplication::applicationDirPath());
        const QStringList Allowed = {"qjpeg", "qjpegd", "qwebp", "qwebpd", "qsvg", "qsvgd"};
        for (const QString& Plugin : QDir(App.filePath("imageformats")).entryList({"*.dll"}, QDir::Files)) {
            QVERIFY2(Allowed.contains(QFileInfo(Plugin).completeBaseName(), Qt::CaseInsensitive), qPrintable(Plugin));
        }
        QVERIFY2(!App.exists("qmltooling"), "QML debugger plugins must not be deployed");
        QFile Conf(App.filePath("qt.conf"));
        if (Conf.open(QIODevice::ReadOnly)) {
            static const QRegularExpression Absolute(QStringLiteral("=\\s*([A-Za-z]:|[\\\\/])"));
            QVERIFY2(!QString::fromUtf8(Conf.readAll()).contains(Absolute), "qt.conf must use relative paths only");
        }
    }

    // --- 7.11 context menus ---

    void ShareLinksAreBuiltOnlyFromWellFormedIds() {
        QCOMPARE(ActionBridge::ShareUrlFor("song", "dQw4w9WgXcQ"), QStringLiteral("https://music.youtube.com/watch?v=dQw4w9WgXcQ"));
        QCOMPARE(ActionBridge::ShareUrlFor("video", "dQw4w9WgXcQ"), QStringLiteral("https://music.youtube.com/watch?v=dQw4w9WgXcQ"));
        QCOMPARE(ActionBridge::ShareUrlFor("playlist", "VLPLabc_DEF-123"), QStringLiteral("https://music.youtube.com/playlist?list=PLabc_DEF-123"));
        QCOMPARE(ActionBridge::ShareUrlFor("album", "MPREb_abc123"), QStringLiteral("https://music.youtube.com/browse/MPREb_abc123"));
        QCOMPARE(ActionBridge::ShareUrlFor("artist", "UCabcdefghijklmnopqrstuv"), QStringLiteral("https://music.youtube.com/channel/UCabcdefghijklmnopqrstuv"));
        // Anything that could smuggle a different URL, path or scheme yields nothing.
        const char* Bad[][2] = {
            {"song", "dQw4w9WgXc"},             // 10 chars
            {"song", "dQw4w9WgXcQQ"},           // 12 chars
            {"song", "dQw4w9WgX&Q"},            // query injection
            {"song", "../../evil"},
            {"playlist", "PL1?x=https://evil"},
            {"playlist", "PL1 2"},
            {"album", "UCnotanalbum"},          // wrong prefix for the kind
            {"artist", "MPREb_notachannel"},
            {"artist", "UC/../../watch"},
            {"mood", "FEmusic_moods"},          // no share page for this kind
            {"song", ""},
        };
        for (const auto& Case : Bad) {
            QVERIFY2(ActionBridge::ShareUrlFor(Case[0], Case[1]).isEmpty(), Case[1]);
        }
        QVERIFY(!ActionBridge::IsValidVideoId(QStringLiteral("dQw4w9WgXcé"))); // non-ASCII
        QVERIFY(ActionBridge::IsValidPlaylistId(QStringLiteral("LM")));
    }

    void PlaylistDuplicatesComeFromTheSyncedCopy() {
        LibrarySnapshot Library;
        Playlist Mine;
        Mine.Id = "PLmine123";
        for (const char* Id : {"aaaaaaaaaaa", "bbbbbbbbbbb", "aaaaaaaaaaa"}) { // a duplicate already inside
            Track T;
            T.VideoId = Id;
            Mine.Tracks.push_back(T);
        }
        Library.Playlists.push_back(Mine);
        // Present ones come back once each, in the order asked; new and invalid ids don't.
        QCOMPARE(ActionBridge::FindDuplicates(Library, "PLmine123", {"ccccccccccc", "aaaaaaaaaaa", "bbbbbbbbbbb", "aaaaaaaaaaa", "bad"}),
                 (QStringList{"aaaaaaaaaaa", "bbbbbbbbbbb"}));
        QVERIFY(ActionBridge::FindDuplicates(Library, "PLmine123", {"ccccccccccc"}).isEmpty());
        QVERIFY(ActionBridge::FindDuplicates(Library, "PLother456", {"aaaaaaaaaaa"}).isEmpty()); // not synced: no claim
        QVERIFY(ActionBridge::FindDuplicates(Library, "bad id!", {"aaaaaaaaaaa"}).isEmpty());
        ActionBridge Actions(nullptr);
        QVERIFY(Actions.playlistDuplicates("PLmine123", {"aaaaaaaaaaa"}).isEmpty()); // no engine, no library
    }

    void ActionsWithoutAnEngineValidateAndToast() {
        ActionBridge Actions(nullptr);
        QSignalSpy Toasts(&Actions, &ActionBridge::toast);
        QVERIFY(!Actions.copyShareLink("song", "not-an-id"));
        QCOMPARE(Toasts.count(), 1);
        QVERIFY(Actions.copyShareLink("song", "dQw4w9WgXcQ")); // guiless runner: no clipboard, still confirms
        QCOMPARE(Toasts.last().first().toString(), QStringLiteral("Link copied"));
        Actions.queueTracks({QVariantMap{{"videoId", "bad"}}}, true);
        QCOMPARE(Toasts.last().first().toString(), QStringLiteral("Nothing to add to the queue"));
        QVERIFY(!Actions.isDownloaded("dQw4w9WgXcQ"));
        QVERIFY(Actions.GetEditablePlaylists().isEmpty());
        QSignalSpy Playlists(&Actions, &ActionBridge::playlistsChanged);
        Actions.SetPlaylistsForTests({QVariantMap{{"playlistId", "PL1"}, {"title", "Mine"}}});
        QCOMPARE(Playlists.count(), 1);
        QCOMPARE(Actions.GetEditablePlaylists().size(), 1);
    }

    // --- 14.7.2 downloads ---

    void DownloadsWithoutAnEngineAreEmpty() {
        ActionBridge Actions(nullptr);
        QVERIFY(Actions.downloadStatus("dQw4w9WgXcQ").isEmpty());
        QVERIFY(Actions.GetDownloadQueue().isEmpty());
        QCOMPARE(Actions.GetDownloadSummary().value("pending").toInt(), 0);
        Actions.retryDownloads();
        Actions.cancelDownloads();
        Actions.removeAllDownloads();
        QVERIFY(Actions.GetDownloads().isEmpty());
    }

    void AnAppStartedInAirplaneModeIsOfflineFromTheStart() {
        const QTemporaryDir Home;
        const QByteArray Before = qgetenv("YTM_DESKTOP_HOME");
        qputenv("YTM_DESKTOP_HOME", Home.path().toUtf8());
        const auto Restore = qScopeGuard([&Before] {
            if (Before.isNull()) {
                qunsetenv("YTM_DESKTOP_HOME");
            } else {
                qputenv("YTM_DESKTOP_HOME", Before);
            }
        });
        const auto Host = std::make_shared<test::FakeAndroidHost>();
        Host->PushNetwork({.bOnline = false, .bUnmetered = false, .bDataSaver = false});
        auto Made = Engine::Create({.bNullAudio = true, .bRunCanary = false, .bAllowFallback = false}, Host);
        QVERIFY(Made.has_value());
        EngineBridge Bridge(Made->get());
        QVERIFY(!Bridge.IsOnline()); // NetworkChanged only reports changes: nothing was sent
        QSignalSpy Changed(&Bridge, &EngineBridge::onlineChanged);
        Host->PushNetwork({.bOnline = true, .bUnmetered = true, .bDataSaver = false});
        QTRY_VERIFY(Bridge.IsOnline());
        QCOMPARE(Changed.count(), 1);
    }

    void DownloadsShowTheirStateUntilTheyAreRemoved() {
        const QTemporaryDir Home;
        const QByteArray Before = qgetenv("YTM_DESKTOP_HOME");
        qputenv("YTM_DESKTOP_HOME", Home.path().toUtf8());
        const auto Restore = qScopeGuard([&Before] {
            if (Before.isNull()) {
                qunsetenv("YTM_DESKTOP_HOME");
            } else {
                qputenv("YTM_DESKTOP_HOME", Before);
            }
        });
        EngineOptions Options{.bNullAudio = true, .bRunCanary = false, .bAllowFallback = false};
        Options.bDownloadsSuspended = true;
        Options.DownloadOpener = [](const std::string& Id, const std::stop_token&) -> Result<DownloadSource> {
            if (Id == "brokenTrk01") {
                return MakeError(ErrorCode::NotFound, "gone");
            }
            return Testing::SourceOf(std::vector<std::uint8_t>(300'000, 7));
        };
        auto Made = Engine::Create(Options);
        QVERIFY(Made.has_value());
        ActionBridge Actions(Made->get());
        QSignalSpy Toasts(&Actions, &ActionBridge::toast);
        Actions.setDownloaded(QVariantMap{{"videoId", "workingTrk1"}, {"title", "Works"}, {"artistsText", "Ann"}}, true);
        Actions.setDownloaded(QVariantMap{{"videoId", "brokenTrk01"}, {"title", "Breaks"}}, true);
        QCOMPARE(Toasts.count(), 2);
        QTRY_COMPARE(Actions.GetDownloadQueue().size(), 2);
        QCOMPARE(Actions.GetDownloadQueue().first().toMap().value("title").toString(), QStringLiteral("Works"));
        QCOMPARE(Actions.GetDownloadQueue().first().toMap().value("artistsText").toString(), QStringLiteral("Ann"));
        QCOMPARE(Actions.downloadStatus("workingTrk1").value("state").toString(), QStringLiteral("queued"));
        QCOMPARE(Actions.GetDownloadSummary().value("pending").toInt(), 2);

        const int Activity = Actions.GetDownloadActivity();
        (*Made)->SetDownloadsSuspended(false);
        QTRY_VERIFY(Actions.isDownloaded("workingTrk1"));
        QTRY_COMPARE(Actions.downloadStatus("brokenTrk01").value("state").toString(), QStringLiteral("failed"));
        QVERIFY(Actions.GetDownloadActivity() > Activity);
        QCOMPARE(Actions.downloadStatus("workingTrk1").value("state").toString(), QStringLiteral("downloaded"));
        QTRY_COMPARE(Actions.GetDownloadQueue().size(), 1); // the failed one stays until it is retried or dropped
        QTRY_COMPARE(Actions.GetDownloads().size(), 1);
        QCOMPARE(Actions.GetDownloads().first().toMap().value("title").toString(), QStringLiteral("Works"));
        QTRY_COMPARE(Toasts.count(), 4); // each download asked for alone says how it ended

        Actions.removeAllDownloads();
        QTRY_VERIFY(Actions.GetDownloads().isEmpty());
        QTRY_VERIFY(Actions.GetDownloadQueue().isEmpty());
        QVERIFY(Actions.downloadStatus("workingTrk1").isEmpty());
    }

    // --- 7.12 settings ---

    void LibraryDefaultTabIsOneOfTheTabs() {
        QTemporaryDir Dir;
        SettingsBridge Bridge(Dir.filePath("settings.json").toStdWString(), nullptr);
        QCOMPARE(Bridge.value("library.default_tab").toString(), QStringLiteral("playlists"));
        QVERIFY(!Bridge.setValue("library.default_tab", "history").isEmpty()); // not a tab
        QVERIFY(!Bridge.setValue("library.default_tab", "").isEmpty());
        QVERIFY(!Bridge.setValue("library.default_tab", 2).isEmpty()); // wrong type
        QCOMPARE(Bridge.value("library.default_tab").toString(), QStringLiteral("playlists"));
        for (const char* Tab : {"songs", "albums", "artists", "subscriptions", "playlists"}) {
            QVERIFY(Bridge.setValue("library.default_tab", QString::fromLatin1(Tab)).isEmpty());
            QCOMPARE(Bridge.value("library.default_tab").toString(), QString::fromLatin1(Tab));
        }
        QCOMPARE(Bridge.choices("library.default_tab").size(), 5);
    }

    /** The phone Library's rows / grid choice (14.6.3, ADR-0308). */
    void LibraryLayoutIsListOrGrid() {
        QTemporaryDir Dir;
        SettingsBridge Bridge(Dir.filePath("settings.json").toStdWString(), nullptr);
        QCOMPARE(Bridge.value("library.layout").toString(), QStringLiteral("list"));
        QVERIFY(!Bridge.setValue("library.layout", "tiles").isEmpty());
        QVERIFY(!Bridge.setValue("library.layout", true).isEmpty()); // wrong type
        QVERIFY(Bridge.setValue("library.layout", "grid").isEmpty());
        QCOMPARE(Bridge.value("library.layout").toString(), QStringLiteral("grid"));
        QCOMPARE(Bridge.choices("library.layout").size(), 2);
    }

    void SettingsValidateEveryKeyBeforeSaving() {
        QTemporaryDir Dir;
        const std::filesystem::path File = Dir.filePath("settings.json").toStdWString();
        {
            Settings Seed; // another writer's key must survive our saves
            QVERIFY(Seed.Load(File));
            Seed.Set<std::string>("ui.theme", "builtin:nord");
            QVERIFY(Seed.Save());
        }
        SettingsBridge Bridge(File, nullptr);
        QSignalSpy Changed(&Bridge, &SettingsBridge::changed);
        QCOMPARE(Bridge.value("playback.quality").toString(), QStringLiteral("auto"));
        QCOMPARE(Bridge.value("playback.normalize").toBool(), true);
        QCOMPARE(Bridge.value("cache.max_mb").toInt(), 2048);

        QVERIFY(!Bridge.setValue("playback.volume_boost", 3).isEmpty());          // not allowlisted
        QVERIFY(!Bridge.setValue("playback.quality", "lossless").isEmpty());      // not a choice
        QVERIFY(!Bridge.setValue("playback.normalize", "yes").isEmpty());         // wrong type
        QVERIFY(!Bridge.setValue("playback.crossfade_seconds", 13).isEmpty());    // out of range
        QVERIFY(!Bridge.setValue("playback.crossfade_seconds", 2.5).isEmpty());   // not whole
        QVERIFY(!Bridge.setValue("library.sync_interval_minutes", 7).isEmpty());  // not a choice
        QVERIFY(!Bridge.setValue("playback.output_device", "C:\\evil").isEmpty());
        QVERIFY(!Bridge.setValue("jam.server_url", "http://jam.example.org").isEmpty());
        QCOMPARE(Changed.count(), 0);

        QVERIFY(Bridge.setValue("playback.quality", "low").isEmpty());
        QVERIFY(Bridge.setValue("playback.crossfade_seconds", 6.0).isEmpty()); // QML numbers are doubles
        QVERIFY(Bridge.setValue("playback.exclusive", true).isEmpty());
        QVERIFY(Bridge.setValue("playback.output_device", "0a1B").isEmpty());
        QVERIFY(Bridge.setValue("jam.server_url", "  wss://jam.example.org/room  ").isEmpty());
        QVERIFY(Bridge.setValue("cache.max_mb", 512).isEmpty());
        QCOMPARE(Changed.count(), 6);
        QVERIFY(!Bridge.needsRestart("playback.quality")); // live since v22 (Engine::SetNetworkPolicy)
        QVERIFY(Bridge.needsRestart("playback.exclusive"));
        QVERIFY(!Bridge.needsRestart("playback.crossfade_seconds"));
        QVERIFY(Bridge.choices("startup.page").contains("library"));

        Settings Saved;
        QVERIFY(Saved.Load(File));
        QCOMPARE(Saved.Get<std::string>("ui.theme", ""), std::string("builtin:nord"));
        QCOMPARE(Saved.Get<std::string>("playback.quality", ""), std::string("low"));
        QCOMPARE(Saved.Get<int>("playback.crossfade_seconds", 0), 6);
        QCOMPARE(Saved.Get<std::string>("jam.server_url", ""), std::string("wss://jam.example.org/room"));

        EngineOptions Options;
        SettingsBridge::ApplyToEngineOptions(Saved, Options);
        QCOMPARE(Options.Quality, AudioQuality::Low);
        QVERIFY(Options.bExclusiveAudio);
        QCOMPARE(Options.CrossfadeSeconds, 6);
        QCOMPARE(Options.OutputDeviceId, std::string("0a1B"));
        QCOMPARE(Options.AudioCacheBytes, 512ull * 1024 * 1024);
        QCOMPARE(Options.LibrarySyncIntervalMinutes, 60); // the default reaches the engine's scheduler (ADR-0170)
        {
            Settings Interval;
            QVERIFY(Interval.Load(File));
            Interval.Set("library.sync_interval_minutes", 7); // hand-edited, not a choice: the default instead
            EngineOptions Hostile;
            SettingsBridge::ApplyToEngineOptions(Interval, Hostile);
            QCOMPARE(Hostile.LibrarySyncIntervalMinutes, 60);
            Interval.Set("library.sync_interval_minutes", 0);
            SettingsBridge::ApplyToEngineOptions(Interval, Hostile);
            QCOMPARE(Hostile.LibrarySyncIntervalMinutes, 0); // manual
        }

        SettingsBridge Reloaded(File, nullptr); // a restart sees the same values
        QCOMPARE(Reloaded.value("playback.quality").toString(), QStringLiteral("low"));
        QCOMPARE(Reloaded.value("cache.max_mb").toInt(), 512);

        // ADR-0038: the playlist search's automatic YouTube Music fallback is opt-in.
        QCOMPARE(Reloaded.value("search.playlistFallbackToGlobal").toBool(), false);
        QVERIFY(!Reloaded.setValue("search.playlistFallbackToGlobal", "yes").isEmpty()); // wrong type
        QVERIFY(Reloaded.setValue("search.playlistFallbackToGlobal", true).isEmpty());
        QCOMPARE(SettingsBridge(File, nullptr).value("search.playlistFallbackToGlobal").toBool(), true);
    }

    void JamServerChoiceDefaultsToAutoAndKeepsOldCustomUrls() {
        // ADR-0186: built-in servers with "auto" by default; installs that already set a URL keep it.
        QTemporaryDir Dir;
        const std::filesystem::path File = Dir.filePath("settings.json").toStdWString();
        {
            SettingsBridge Fresh(File, nullptr);
            QCOMPARE(Fresh.jamServerChoice(), QStringLiteral("auto"));
            const QVariantList Servers = Fresh.jamServers();
            QCOMPARE(Servers.size(), 2);
            QCOMPARE(Servers[0].toMap().value("id").toString(), QStringLiteral("eu-1"));
            QVERIFY(Servers[1].toMap().value("url").toString().startsWith("https://"));
            QVERIFY(Fresh.setValue("jam.server_url", "wss://jam.example.org").isEmpty());
            QCOMPARE(Fresh.jamServerChoice(), QStringLiteral("custom")); // a URL from before, no jam.server yet
            QVERIFY(!Fresh.setValue("jam.server", "mars-1").isEmpty());
            QVERIFY(!Fresh.setValue("jam.server", 1).isEmpty());
            QVERIFY(Fresh.setValue("jam.server", "us-1").isEmpty());
            QCOMPARE(Fresh.jamServerChoice(), QStringLiteral("us-1"));
        }
        Settings Saved;
        QVERIFY(Saved.Load(File));
        QCOMPARE(Saved.Get<std::string>("jam.server", ""), std::string("us-1"));
        QCOMPARE(Saved.Get<std::string>("jam.server_url", ""), std::string("wss://jam.example.org"));
        SettingsBridge Reloaded(File, nullptr);
        QCOMPARE(Reloaded.jamServerChoice(), QStringLiteral("us-1"));
        QVERIFY(Reloaded.setValue("jam.server", "auto").isEmpty());
        QCOMPARE(Reloaded.jamServerChoice(), QStringLiteral("auto"));
    }

    void JamServerKeySettingIsValidatedAndCanonical() {
        // ADR-0190: one or two base64url Ed25519 keys for a custom server; empty = unverified.
        QTemporaryDir Dir;
        const std::filesystem::path File = Dir.filePath("settings.json").toStdWString();
        SettingsBridge Bridge(File, nullptr);
        QVERIFY(Bridge.setValue("jam.server_key", "").isEmpty());
        QVERIFY(!Bridge.setValue("jam.server_key", "not a key").isEmpty());
        QVERIFY(!Bridge.setValue("jam.server_key", "6kpsY+KcUgq/9VB7Ey7F+ZVHdq6+vnuSQh7qaRRG0iw").isEmpty()); // standard base64
        QVERIFY(Bridge.setValue("jam.server_key", " 6kpsY-KcUgq-9VB7Ey7F-ZVHdq6-vnuSQh7qaRRG0iw  AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA ").isEmpty());
        Settings Saved;
        QVERIFY(Saved.Load(File));
        QCOMPARE(Saved.Get<std::string>("jam.server_key", ""), std::string("6kpsY-KcUgq-9VB7Ey7F-ZVHdq6-vnuSQh7qaRRG0iw,AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"));
    }

    void JamBridgeShowsTheServerLine() {
        JamBridge Bridge(nullptr);
        JamClientSnapshot S;
        S.Connection = JamConnectionState::Connected;
        S.ServerUrl = "https://52.19.60.1";
        S.ServerLabel = "Europe (Ireland)";
        S.ServerTrust = JamServerTrustState::Verified;
        S.ServerKeyFingerprint = "fe81 2c12 f3ab 4ce6";
        Bridge.ApplySnapshot(S);
        QCOMPARE(Bridge.GetServerLabel(), QStringLiteral("Europe (Ireland)"));
        QCOMPARE(Bridge.GetServerTrust(), QStringLiteral("verified"));
        QCOMPARE(Bridge.GetServerKeyFingerprint(), QStringLiteral("fe81 2c12 f3ab 4ce6"));
        S.ServerLabel.clear();
        S.ServerUrl = "wss://jam.example.org";
        S.ServerTrust = JamServerTrustState::Unverified;
        S.ServerKeyFingerprint.clear();
        Bridge.ApplySnapshot(S);
        QCOMPARE(Bridge.GetServerLabel(), QStringLiteral("wss://jam.example.org"));
        QCOMPARE(Bridge.GetServerTrust(), QStringLiteral("unverified"));
        S.ServerTrust = JamServerTrustState::None;
        Bridge.ApplySnapshot(S);
        QVERIFY(Bridge.GetServerTrust().isEmpty());
    }

    void HandEditedOutOfRangeSettingsReadAsDefaults() {
        QTemporaryDir Dir;
        const QString Path = Dir.filePath("settings.json");
        QFile F(Path);
        QVERIFY(F.open(QIODevice::WriteOnly));
        F.write(R"({"schema_version":1,"playback":{"quality":"ultra","crossfade_seconds":99,"output_device":"zz:x"},"cache":{"max_mb":1}})");
        F.close();
        SettingsBridge Bridge(Path.toStdWString(), nullptr);
        QCOMPARE(Bridge.value("playback.quality").toString(), QStringLiteral("auto"));
        QCOMPARE(Bridge.value("playback.crossfade_seconds").toInt(), 0);
        Settings Store;
        QVERIFY(Store.Load(Path.toStdWString()));
        EngineOptions Options;
        SettingsBridge::ApplyToEngineOptions(Store, Options);
        QCOMPARE(Options.Quality, AudioQuality::Auto);
        QCOMPARE(Options.CrossfadeSeconds, 12); // clamped
        QVERIFY(Options.OutputDeviceId.empty()); // not hex: system default
        QCOMPARE(Options.AudioCacheBytes, 256ull * 1024 * 1024); // clamped to the minimum
    }

    void JamServerUrlMustBeSecureAndCredentialFree() {
        QVERIFY(SettingsBridge::ValidateJamServerUrl("").isEmpty());
        QVERIFY(SettingsBridge::ValidateJamServerUrl("wss://jam.example.org").isEmpty());
        QVERIFY(SettingsBridge::ValidateJamServerUrl("https://jam.example.org:8443/v1").isEmpty());
        // Plain ws/http only for a server on this PC (10.6, tests and development).
        QVERIFY(SettingsBridge::ValidateJamServerUrl("ws://127.0.0.1:8787").isEmpty());
        QVERIFY(SettingsBridge::ValidateJamServerUrl("http://localhost:8787").isEmpty());
        QVERIFY(!SettingsBridge::ValidateJamServerUrl("ws://192.168.1.5:8787").isEmpty());
        QVERIFY(!SettingsBridge::ValidateJamServerUrl("wss://jam.example.org/?room=1").isEmpty());
        for (const char* Bad : {"http://jam.example.org", "ws://jam.example.org", "file:///C:/x", "javascript:alert(1)", "wss://", "wss://user:pw@jam.example.org",
                                "wss://jam.example.org/#x", "wss://jam example.org", "jam.example.org", R"(\\server\share)"}) {
            QVERIFY2(!SettingsBridge::ValidateJamServerUrl(Bad).isEmpty(), Bad);
        }
        QVERIFY(!SettingsBridge::ValidateJamServerUrl(QStringLiteral("wss://a.org/") + QString(3000, 'a')).isEmpty());
    }

    void LogLevelsAreValidatedAppliedAndRestored() {
        QTemporaryDir Dir;
        const std::filesystem::path File = Dir.filePath("settings.json").toStdWString();
        SettingsBridge Bridge(File, nullptr);
        QVERIFY(!Bridge.setLogLevel("LogNoSuchThing", "debug").isEmpty());
        QVERIFY(!Bridge.setLogLevel("LogCache", "loud").isEmpty());
        QVERIFY(Bridge.setLogLevel("LogCache", "debug").isEmpty());
        QCOMPARE(Logger::GetLogger().GetCategoryLevel("LogCache"), LogLevel::Debug);
        bool bListed = false;
        for (const QVariant& Row : Bridge.logCategories()) {
            if (Row.toMap().value("name") == "LogCache") {
                bListed = Row.toMap().value("level") == "debug";
            }
        }
        QVERIFY(bListed);
        Logger::GetLogger().SetCategoryLevel("LogCache", LogLevel::Info);
        Settings Store;
        QVERIFY(Store.Load(File));
        SettingsBridge::ApplyLogLevels(Store); // what main() does at startup
        QCOMPARE(Logger::GetLogger().GetCategoryLevel("LogCache"), LogLevel::Debug);
        Logger::GetLogger().SetCategoryLevel("LogCache", LogLevel::Info);
    }

    // --- 9.9 diagnostic bundle ---

    void DiagnosticSummaryHidesFreeTextSettings() {
        QTemporaryDir Dir;
        SettingsBridge Bridge(Dir.filePath("settings.json").toStdWString(), nullptr);
        QVERIFY(Bridge.setValue("discord.client_id", "123456789012345678").isEmpty());
        QVERIFY(Bridge.setValue("jam.server_url", "wss://jam.example.org/").isEmpty());
        QVERIFY(Bridge.setValue("playback.quality", "low").isEmpty());
        QVERIFY(Bridge.setValue("hotkeys.next", "Ctrl+Alt+Right").isEmpty());
        const QString Summary = Bridge.DiagnosticSettingsSummary();
        QVERIFY2(Summary.contains("playback.quality = low"), qPrintable(Summary));
        QVERIFY(Summary.contains("discord.client_id = <set>"));
        QVERIFY(Summary.contains("jam.server_url = <set>"));
        QVERIFY(Summary.contains("playback.output_device = <empty>"));
        QVERIFY(Summary.contains("hotkeys.next = Ctrl+Alt+Right"));
        QVERIFY(Summary.contains("windows.prevent_sleep = true"));
        QVERIFY(!Summary.contains("123456789012345678"));
        QVERIFY(!Summary.contains("example.org"));
    }

    void DiagnosticBundleRefusesNonLocalFolders() {
        QTemporaryDir Dir;
        SettingsBridge Bridge(Dir.filePath("settings.json").toStdWString(), nullptr);
        QSignalSpy Saved(&Bridge, &SettingsBridge::diagnosticBundleSaved);
        Bridge.saveDiagnosticBundle(QUrl("https://example.org/upload"));
        Bridge.saveDiagnosticBundle(QUrl("file://server/share"));
        QCOMPARE(Saved.count(), 2);
        QCOMPARE(Saved.at(0).at(0).toBool(), false);
        QCOMPARE(Saved.at(1).at(0).toBool(), false);
        QVERIFY(!Bridge.IsDiagnosticsBusy());
    }

    void DiagnosticBundleIsWrittenToThePickedFolder() {
        QTemporaryDir Dir;
        SettingsBridge Bridge(Dir.filePath("settings.json").toStdWString(), nullptr);
        QSignalSpy Saved(&Bridge, &SettingsBridge::diagnosticBundleSaved);
        Bridge.saveDiagnosticBundle(QUrl::fromLocalFile(Dir.path()));
        QVERIFY(Bridge.IsDiagnosticsBusy());
        QVERIFY(Saved.wait(20000));
        QCOMPARE(Saved.at(0).at(0).toBool(), true);
        const QString Path = Saved.at(0).at(1).toString();
        QVERIFY2(QFileInfo(Path).isFile() && Path.endsWith(".zip"), qPrintable(Path));
        QVERIFY(!Bridge.IsDiagnosticsBusy()); // (the clipboard part is checked live: this runner has no GUI)
    }

    // --- 7.14 error UX ---

    void PlayerBridgeReportsRegionUnavailableTracksAndErrors() {
        PlayerBridge Player(nullptr);
        QSignalSpy Errors(&Player, &PlayerBridge::playbackError);
        QSignalSpy WebView(&Player, &PlayerBridge::webViewOutdated);
        PlaybackSnapshot S;
        S.UnavailableVideoIds = {"regionlock0"}; // skipped: no LastError
        Player.Apply(S);
        QVERIFY(Player.isUnavailable("regionlock0"));
        QCOMPARE(Player.GetUnavailableRevision(), 1);
        QCOMPARE(Errors.count(), 1);
        QVERIFY(Errors.last().at(1).toBool());
        Player.Apply(S); // same snapshot again: no repeat toast
        QCOMPARE(Errors.count(), 1);
        S.LastError = "Song: network down";
        S.LastErrorCode = ErrorCode::NetworkUnavailable;
        S.LastErrorVideoId = "aaaaaaaaaaa";
        Player.Apply(S);
        QCOMPARE(Errors.count(), 2);
        QVERIFY(!Errors.last().at(1).toBool());
        S.LastError = "Song: WebView2 too old";
        S.LastErrorCode = ErrorCode::WebViewOutdated;
        Player.Apply(S);
        QCOMPARE(WebView.count(), 1);
        QCOMPARE(Errors.count(), 2);
    }

    void SignInFailuresAreRoutedByCode() {
        EngineBridge Bridge(nullptr);
        QSignalSpy Outdated(&Bridge, &EngineBridge::webViewOutdated);
        QSignalSpy Finished(&Bridge, &EngineBridge::signInFinished);
        Bridge.ReportSignInFailure(ErrorCode::WebViewOutdated, "runtime 120.0 is older than 157.0.4341.46");
        QCOMPARE(Outdated.count(), 1);
        QCOMPARE(Outdated.last().first().toString(), QStringLiteral("157.0.4341.46"));
        QCOMPARE(Bridge.GetWebViewMinimumVersion(), QStringLiteral("157.0.4341.46"));
        Bridge.ReportSignInFailure(ErrorCode::Cancelled, "closed");
        QCOMPARE(Finished.count(), 0); // closing the window isn't an error
        Bridge.ReportSignInFailure(ErrorCode::NetworkUnavailable, "offline");
        QCOMPARE(Finished.count(), 1);
        QVERIFY(!Finished.last().first().toBool());
    }

    // 1.7.3: the account switcher shows names only (no page ids reach QML), switching by row; the
    // choice round-trips through settings.json into EngineOptions, and hostile values are dropped.
    void AccountSwitcherRowsAndPersistedIdentity() {
        EngineBridge Bridge(nullptr);
        QSignalSpy Changed(&Bridge, &EngineBridge::accountsChanged);
        AccountListEntry Main;
        Main.Name = "Main";
        Main.bSelected = true;
        AccountListEntry Brand;
        Brand.Identity = *AccountIdentity::Make(1, "100000000000000000001");
        Brand.Name = "Brand";
        Brand.Handle = "@brand";
        Bridge.SetAccountRows({Main, Brand});
        QCOMPARE(Changed.count(), 1);
        const QVariantList Rows = Bridge.GetAccounts();
        QCOMPARE(Rows.size(), 2);
        const QVariantMap Second = Rows[1].toMap();
        QCOMPARE(Second.value("name").toString(), QStringLiteral("Brand"));
        QVERIFY(Second.value("brand").toBool());
        QCOMPARE(Second.value("authUser").toInt(), 1);
        for (const QVariant& Value : Second) {
            QVERIFY(!Value.toString().contains(QStringLiteral("100000000000000000001"))); // the page id stays in C++
        }
        Bridge.switchAccount(5);  // out of range: ignored
        Bridge.switchAccount(-1); // ditto, and no engine: nothing to call
        QCOMPARE(Bridge.IsSwitchingAccount(), false);

        QTemporaryDir Dir;
        const std::filesystem::path File = std::filesystem::path(Dir.path().toStdWString()) / "settings.json";
        {
            Settings Other;
            (void)Other.Load(File);
            Other.Set("ui.theme", std::string("dark")); // somebody else's key survives
            QVERIFY(Other.Save().has_value());
        }
        QVERIFY(EngineBridge::PersistIdentity(File, Brand.Identity));
        Settings Saved;
        QVERIFY(Saved.Load(File).has_value());
        QCOMPARE(Saved.Get<std::string>("ui.theme", ""), std::string("dark"));
        EngineOptions Options;
        SettingsBridge::ApplyToEngineOptions(Saved, Options);
        QCOMPARE(Options.AuthUser, 1);
        QCOMPARE(Options.PageId, std::string("100000000000000000001"));

        Saved.Set("account.auth_user", 99);
        Saved.Set("account.page_id", std::string("..\\..\\evil"));
        EngineOptions Hostile;
        SettingsBridge::ApplyToEngineOptions(Saved, Hostile);
        QVERIFY(Hostile.AuthUser >= 0 && Hostile.AuthUser <= AccountIdentity::MaxAuthUser);
        QVERIFY(Hostile.PageId.empty());
    }

    // v16: a non-active account can be removed; the active one and keyless rows can't; removed
    // rows are flagged (QML hides them from the menu) and can't be switched to or made default.
    void RemovedAccountsAreFlaggedAndGuarded() {
        AccountListEntry Main;
        Main.Name = "Main";
        Main.bSelected = true;
        Main.AccountKey = AccountDirectory::MakeAccountKey("200000000000000000001", "");
        AccountListEntry Other;
        Other.Identity = *AccountIdentity::Make(1);
        Other.Name = "Other";
        Other.AccountKey = AccountDirectory::MakeAccountKey("200000000000000000002", "");
        AccountListEntry Gone = Other;
        Gone.Identity = *AccountIdentity::Make(2);
        Gone.Name = "Gone";
        Gone.AccountKey = AccountDirectory::MakeAccountKey("200000000000000000003", "");
        Gone.bRemoved = true;
        AccountListEntry Keyless;
        Keyless.Identity = *AccountIdentity::Make(3);
        Keyless.Name = "Keyless";
        EngineBridge Bridge(nullptr, nullptr, {});
        Bridge.SetAccountRows({Main, Other, Gone, Keyless});
        const QVariantList Rows = Bridge.GetAccounts();
        QVERIFY(!Rows[0].toMap().value("canRemove").toBool()); // the active one: sign out instead
        QVERIFY(Rows[1].toMap().value("canRemove").toBool());
        QVERIFY(!Rows[1].toMap().value("removed").toBool());
        QVERIFY(Rows[2].toMap().value("removed").toBool());
        QVERIFY(!Rows[2].toMap().value("canBeDefault").toBool());
        QVERIFY(!Rows[3].toMap().value("canRemove").toBool()); // no key: nothing to remember it by
        QSignalSpy Toast(&Bridge, &EngineBridge::toast);
        Bridge.removeAccount(0);  // active: ignored
        Bridge.removeAccount(9);  // out of range
        Bridge.switchAccount(2);  // removed: never switched to
        Bridge.restoreAccount(1); // not removed: ignored
        QCOMPARE(Toast.count(), 0);
        QVERIFY(!Bridge.IsSwitchingAccount());
    }

    // v13: the default account is chosen by row, stored as its account key (a hash) and never
    // shown to QML; rows without a key can't be the default; a hand-edited bad key is ignored.
    void DefaultAccountIsSetByRowAndPersistedAsAKey() {
        QTemporaryDir Dir;
        const std::filesystem::path File = std::filesystem::path(Dir.path().toStdWString()) / "settings.json";
        const std::string MainKey = AccountDirectory::MakeAccountKey("200000000000000000001", "");
        const std::string BrandKey = AccountDirectory::MakeAccountKey("200000000000000000001", "100000000000000000001");
        AccountListEntry Main;
        Main.Name = "Main";
        Main.bSelected = true;
        Main.AccountKey = MainKey;
        AccountListEntry Brand;
        Brand.Identity = *AccountIdentity::Make(0, "100000000000000000001");
        Brand.Name = "Brand";
        Brand.AccountKey = BrandKey;
        AccountListEntry Keyless;
        Keyless.Identity = *AccountIdentity::Make(2);
        Keyless.Name = "Keyless";
        {
            EngineBridge Bridge(nullptr, nullptr, File);
            QVERIFY(!Bridge.HasDefaultAccount());
            Bridge.SetAccountRows({Main, Brand, Keyless});
            QVERIFY(!Bridge.GetAccounts()[0].toMap().value("isDefault").toBool());
            QVERIFY(Bridge.GetAccounts()[0].toMap().value("canBeDefault").toBool());
            QVERIFY(!Bridge.GetAccounts()[2].toMap().value("canBeDefault").toBool());

            QSignalSpy Changed(&Bridge, &EngineBridge::accountsChanged);
            QSignalSpy Toast(&Bridge, &EngineBridge::toast);
            Bridge.setDefaultAccount(2);  // no key: ignored
            Bridge.setDefaultAccount(9);  // out of range: ignored
            Bridge.setDefaultAccount(-1); // ditto
            QCOMPARE(Changed.count(), 0);
            Bridge.setDefaultAccount(1);
            QCOMPARE(Changed.count(), 1);
            QCOMPARE(Toast.count(), 1);
            QVERIFY(Bridge.HasDefaultAccount());
            QCOMPARE(Bridge.GetDefaultAccountName(), QStringLiteral("Brand"));
            const QVariantList Rows = Bridge.GetAccounts();
            QVERIFY(!Rows[0].toMap().value("isDefault").toBool());
            QVERIFY(Rows[1].toMap().value("isDefault").toBool());
            for (const QVariant& RowValue : Rows) {
                for (const QVariant& Value : RowValue.toMap()) {
                    QVERIFY(!Value.toString().contains(QString::fromStdString(BrandKey))); // keys stay in C++
                }
            }
            Bridge.setDefaultAccount(1); // already the default: nothing
            QCOMPARE(Changed.count(), 1);
        }
        Settings Saved;
        QVERIFY(Saved.Load(File).has_value());
        QCOMPARE(Saved.Get<std::string>("account.default_key", ""), BrandKey);
        EngineOptions Options;
        SettingsBridge::ApplyToEngineOptions(Saved, Options);
        QCOMPARE(Options.DefaultAccountKey, BrandKey);
        {
            EngineBridge Reloaded(nullptr, nullptr, File); // the default survives a restart
            QVERIFY(Reloaded.HasDefaultAccount());
            Reloaded.SetAccountRows({Main, Brand});
            QVERIFY(Reloaded.GetAccounts()[1].toMap().value("isDefault").toBool());
            Reloaded.clearDefaultAccount();
            QVERIFY(!Reloaded.HasDefaultAccount());
            QVERIFY(!Reloaded.GetAccounts()[1].toMap().value("isDefault").toBool());
        }
        QVERIFY(Saved.Load(File).has_value());
        QCOMPARE(Saved.Get<std::string>("account.default_key", "x"), std::string());

        // Hand-edited garbage is ignored everywhere.
        QVERIFY(!EngineBridge::PersistDefaultAccount(File, "../../evil"));
        Saved.Set("account.default_key", std::string("ZZZZ456789abcdef"));
        QVERIFY(Saved.Save().has_value());
        EngineOptions Hostile;
        SettingsBridge::ApplyToEngineOptions(Saved, Hostile);
        QVERIFY(Hostile.DefaultAccountKey.empty());
        EngineBridge Ignoring(nullptr, nullptr, File);
        QVERIFY(!Ignoring.HasDefaultAccount());

        QCOMPARE(EngineBridge::DefaultUnavailableMessage(QStringLiteral("Main")),
                 QStringLiteral("Your default account isn't signed in, so Unrecorded opened Main."));
        QVERIFY(!EngineBridge::DefaultUnavailableMessage({}).isEmpty());
    }

    // User report 2026-11-26 "everything is laggy": freezes are now logged with the GUI stack.
    void UiStallWatchdogCatchesAFrozenGuiThread() {
        UiStallWatchdog Watchdog(std::chrono::milliseconds{150});
        QTest::qWait(300); // let the heartbeat run
        QCOMPARE(Watchdog.GetStallCount(), 0);
        std::this_thread::sleep_for(std::chrono::milliseconds{450}); // block the GUI thread
        QTRY_COMPARE_WITH_TIMEOUT(Watchdog.GetStallCount(), 1, 2000);
        QTest::qWait(300);
        QCOMPARE(Watchdog.GetStallCount(), 1); // one freeze, one report
    }

    // Seen live 2026-11-26: the watchdog suspended the GUI thread inside malloc, then allocated
    // itself and waited for the heap lock forever. Capturing a thread that allocates nonstop
    // must always come back, with frames.
    void CapturingAThreadThatAllocatesNeverDeadlocks() {
        std::atomic<bool> bStop{false};
        std::atomic<unsigned long> ThreadId{0};
        std::thread Busy([&] {
            ThreadId = GetCurrentThreadId();
            while (!bStop) {
                std::vector<std::string> Garbage(64, std::string(100, 'x')); // the heap lock, constantly
            }
        });
        QTRY_VERIFY(ThreadId != 0);
        auto Done = std::async(std::launch::async, [&] {
            int WithFrames = 0;
            for (int I = 0; I < 200; ++I) {
                WithFrames += CrashReporter::CaptureThreadStack(ThreadId).find('!') != std::string::npos ? 1 : 0;
            }
            return WithFrames;
        });
        const bool bFinished = Done.wait_for(std::chrono::seconds{30}) == std::future_status::ready;
        bStop = true;
        Busy.join();
        QVERIFY2(bFinished, "CaptureThreadStack deadlocked against a thread inside the allocator");
        QCOMPARE(Done.get(), 200);
    }

    void PostToGuiIsDroppedForDeletedObjects() {
        auto* Target = new QObject();
        bool bRan = false;
        const QPointer<QObject> Guard(Target); // made on the GUI thread, as the callers do
        std::thread Worker([&, Guard] { PostToGui(Guard, [&] { bRan = true; }); });
        Worker.join();
        delete Target; // before the event loop runs
        QTest::qWait(50);
        QVERIFY(!bRan);
    }

    // --- The Jam (10.7) ---

    /** Join input: links and bare tokens pass, anything else gets a reason. */
    void JamJoinInputValidation() {
        QVERIFY(JamBridge::validateJoinInput(QStringLiteral("unrecorded://jam/2flzG2b_lvlpJcFGnwALMA")).isEmpty());
        QVERIFY(JamBridge::validateJoinInput(QStringLiteral("  2flzG2b_lvlpJcFGnwALMA ")).isEmpty());
        QVERIFY(!JamBridge::validateJoinInput(QStringLiteral("https://evil.example/2flzG2b_lvlpJcFGnwALMA")).isEmpty());
        QVERIFY(!JamBridge::validateJoinInput(QStringLiteral("unrecorded://jam/<script>")).isEmpty());
    }

    /** A snapshot maps to QML values: host first, "added by" names, sync flags, chat backfill. */
    void JamBridgeMapsTheRoom() {
        JamBridge Bridge(nullptr);
        QSignalSpy Changed(&Bridge, &JamBridge::changed);
        QSignalSpy ChatChanged(&Bridge, &JamBridge::chatChanged);
        JamClientSnapshot S;
        S.Connection = JamConnectionState::Reconnecting;
        S.bHasRoom = true;
        S.SelfId = "selfselfselfselfselfse";
        S.bResyncing = true;
        S.ShareLink = "unrecorded://jam/2flzG2b_lvlpJcFGnwALMA";
        S.Room.SessionId = "AAAAAAAAAAAAAAAAAAAAAA";
        S.Room.Name = "Friday";
        S.Room.HostId = "hosthosthosthosthostho";
        S.Room.Participants = {{.ParticipantId = "selfselfselfselfselfse", .DisplayName = "Me", .AvatarUrl = {}, .ChannelId = {}, .JoinedAtMs = 2},
                               {.ParticipantId = "hosthosthosthosthostho", .DisplayName = "<b>Host</b>", .AvatarUrl = {}, .ChannelId = {}, .JoinedAtMs = 1}};
        JamQueueItem Item;
        Item.ItemId = "q2";
        Item.Track.VideoId = "dQw4w9WgXcQ";
        Item.Track.Title = "Song";
        Item.AddedBy = "hosthosthosthosthostho";
        S.Room.Queue = {Item};
        JamQueueItem Gone = Item;
        Gone.ItemId = "q3";
        Gone.AddedBy = "leftleftleftleftleftle";
        S.Room.Queue.push_back(Gone);
        S.Room.RecentChat = {{.MessageId = "m1", .ParticipantId = "hosthosthosthosthostho", .DisplayName = "<b>Host</b>", .Text = "<img src=x>", .SentAtMs = 3}};
        S.Sync.State = JamSyncState::Unavailable;
        S.Sync.bUnavailableHere = true;
        S.Sync.bHardSeekOnly = true;
        Bridge.ApplySnapshot(S);

        QCOMPARE(Changed.count(), 1);
        QCOMPARE(ChatChanged.count(), 1);
        QVERIFY(Bridge.IsActive());
        QVERIFY(Bridge.IsResyncing());
        QVERIFY(Bridge.IsUnavailableHere());
        QVERIFY(Bridge.IsHardSeekOnly());
        QVERIFY(!Bridge.IsHost());
        QCOMPARE(Bridge.GetConnection(), QStringLiteral("reconnecting"));
        QCOMPARE(Bridge.GetSyncState(), QStringLiteral("unavailable"));
        const QVariantList People = Bridge.GetParticipants();
        QCOMPARE(People.size(), 2);
        QCOMPARE(People[0].toMap().value("name").toString(), QStringLiteral("<b>Host</b>")); // host first, text kept verbatim (QML renders it as plain text)
        QVERIFY(People[0].toMap().value("isHost").toBool());
        QVERIFY(People[1].toMap().value("isSelf").toBool());
        const QVariantList Queue = Bridge.GetQueue();
        QCOMPARE(Queue[0].toMap().value("addedBy").toString(), QStringLiteral("<b>Host</b>"));
        QCOMPARE(Queue[1].toMap().value("addedBy").toString(), QStringLiteral("Someone who left"));
        QCOMPARE(Bridge.GetChat().size(), 1);
        QCOMPARE(Bridge.GetChat()[0].toMap().value("text").toString(), QStringLiteral("<img src=x>"));
        QCOMPARE(Bridge.GetReactionSet().size(), 12);

        S.Connection = JamConnectionState::Ended;
        S.EndReason = "You left the Jam.";
        Bridge.ApplySnapshot(S);
        QVERIFY(!Bridge.IsActive());
        QVERIFY(!Bridge.IsResyncing()); // the pill only shows in a live Jam
    }

    /** Every Jam QML file renders participant text as plain text (no rich text from other people). */
    void JamQmlUsesPlainTextOnly() {
        const QDir Dir(QStringLiteral(YTM_APP_QML_DIR "/jam"));
        const QStringList Files = Dir.entryList({QStringLiteral("*.qml")});
        QVERIFY(Files.size() >= 4);
        for (const QString& Name : Files) {
            QFile F(Dir.filePath(Name));
            QVERIFY(F.open(QIODevice::ReadOnly));
            const QString Text = QString::fromUtf8(F.readAll());
            QVERIFY2(!Text.contains(QStringLiteral("RichText")) && !Text.contains(QStringLiteral("StyledText")) && !Text.contains(QStringLiteral("MarkdownText")),
                     qPrintable(Name));
            QVERIFY2(!Text.contains(QStringLiteral("onLinkActivated")), qPrintable(Name));
            // Raw Text items must say PlainText (Label already does).
            const qsizetype RawTexts = Text.count(QRegularExpression(QStringLiteral("\\bText \\{")));
            QVERIFY2(RawTexts <= Text.count(QStringLiteral("Text.PlainText")), qPrintable(Name));
        }
    }

    // --- 14.5: the phone form factor, dynamic colour and the platform interface ---
    void MobileFormFactorHasItsOwnMotionAndNoDesktopFont() {
        const auto Owner = Theme::MakeStandalone();
        Theme& T = *Owner;
        const int DesktopPage = T.GetMotion().value(QStringLiteral("page")).toInt();
        T.SetFormFactor(Theme::FormFactor::Mobile);
        QVERIFY(T.IsMobile());
        QCOMPARE(T.GetMotion().value(QStringLiteral("page")).toInt(), 300);
        QCOMPARE(T.GetMotion().value(QStringLiteral("panel")).toInt(), 350);
        QVERIFY(T.GetMotion().value(QStringLiteral("page")).toInt() != DesktopPage);
        // The system font (Roboto / the OEM's) on phones: kept as "system", but QML always gets a
        // real family name, never "" (Qt resolves "" to a bitmap font on Windows, ADR-0303).
        QVERIFY(T.IsSystemFont());
        QVERIFY(!T.GetFontFamily().isEmpty());
        QCOMPARE(T.GetFontFamily(), Theme::SystemFontFamily());
        QVERIFY(!T.ToJson().contains(QStringLiteral("fontFamily"))); // "system" isn't exported as a name
        // A theme's top-level motion is the desktop's; phones read mobile.motion.
        QJsonObject Doc{{"name", "T"},
                        {"motion", QJsonObject{{"page", 111}}},
                        {"mobile", QJsonObject{{"motion", QJsonObject{{"page", 280}, {"panel", 5000}}}}}};
        const QStringList Problems = T.Load(Doc);
        QCOMPARE(T.GetMotion().value(QStringLiteral("page")).toInt(), 280);
        QVERIFY2(!Problems.isEmpty(), "an out-of-range mobile.motion value is reported");
        QCOMPARE(T.GetMotion().value(QStringLiteral("panel")).toInt(), 350); // rejected value keeps the default
        const QJsonObject Out = T.ToJson();
        QVERIFY(Out.contains(QStringLiteral("mobile")));
        QVERIFY(!Out.contains(QStringLiteral("motion")));
        // Android's animator scale multiplies every duration; 0 turns motion off.
        T.SetSystemMotionScale(0.5);
        QCOMPARE(T.GetMotion().value(QStringLiteral("page")).toInt(), 140);
        T.SetSystemMotionScale(0);
        QVERIFY(!T.IsAnimationsEnabled());
        QCOMPARE(T.GetMotion().value(QStringLiteral("page")).toInt(), 0);
        T.SetSystemMotionScale(1);
        QVERIFY(T.IsAnimationsEnabled());
        // Desktop ignores the mobile section (and says nothing about it).
        T.SetFormFactor(Theme::FormFactor::Desktop);
        QVERIFY(T.Load(Doc).isEmpty() || !T.Load(Doc).join(' ').contains(QStringLiteral("mobile")));
        QCOMPARE(T.GetMotion().value(QStringLiteral("page")).toInt(), 111);
    }

    void DynamicColourThemesMeetContrastForAnySeed() {
        const QStringList Seeds{"#6750a4", "#3b6ea5", "#b3261e", "#ffd600", "#00a86b", "#808080", "#000000", "#ffffff", "#ff00ff"};
        for (const QString& Seed : Seeds) {
            const DynamicColourTheme::Palette P = DynamicColourTheme::TonesFromSeed(QColor(Seed));
            QVERIFY2(DynamicColourTheme::IsComplete(P), qPrintable(Seed));
            for (const bool bDark : {true, false}) {
                const QJsonObject Doc = DynamicColourTheme::Build(P, bDark);
                const QString What = Seed + (bDark ? QStringLiteral(" dark") : QStringLiteral(" light"));
                QVERIFY2(!Doc.isEmpty(), qPrintable(What));
                QCOMPARE(Doc.value(QStringLiteral("name")).toString(), QStringLiteral("System colours"));
                const QJsonObject C = Doc.value(QStringLiteral("colors")).toObject();
                const auto Col = [&C](const char* Key) { return QColor(C.value(QLatin1String(Key)).toString()); };
                QVERIFY2(DynamicColourTheme::Contrast(Col("textPrimary"), Col("background")) >= 4.5, qPrintable(What));
                QVERIFY2(DynamicColourTheme::Contrast(Col("textPrimary"), Col("surfaceRaised")) >= 4.5, qPrintable(What));
                QVERIFY2(DynamicColourTheme::Contrast(Col("textSecondary"), Col("background")) >= 4.5, qPrintable(What));
                QVERIFY2(DynamicColourTheme::Contrast(Col("accent"), Col("background")) >= 3.0, qPrintable(What));
                QVERIFY2(DynamicColourTheme::Contrast(Col("accentText"), Col("accent")) >= 4.5, qPrintable(What));
                // The theme loads cleanly into a real Theme.
                const auto Owner = Theme::MakeStandalone();
                QVERIFY2(Owner->Load(Doc).isEmpty(), qPrintable(What + QStringLiteral(": ") + Owner->Load(Doc).join(QStringLiteral("; "))));
            }
        }
        // An incomplete palette builds nothing.
        DynamicColourTheme::Palette Missing = DynamicColourTheme::TonesFromSeed(QColor("#6750a4"));
        Missing.Neutral2.remove(500);
        QVERIFY(!DynamicColourTheme::IsComplete(Missing));
        QVERIFY(DynamicColourTheme::Build(Missing, true).isEmpty());
    }

    void SystemColoursThemeIsListedOnlyWhenOffered() {
        QTemporaryDir Dir;
        const auto Owner = Theme::MakeStandalone();
        ThemeManager M(*Owner, Dir.filePath("themes").toStdWString(), Dir.filePath("settings.json").toStdWString());
        QCOMPARE(M.GetThemes().size(), 5);
        QVERIFY(!M.apply(QStringLiteral("builtin:system")));
        const QJsonObject Doc = DynamicColourTheme::Build(DynamicColourTheme::TonesFromSeed(QColor("#3b6ea5")), true);
        M.SetSystemColours(Doc);
        const QVariantList Themes = M.GetThemes();
        QCOMPARE(Themes.size(), 6);
        QCOMPARE(Themes[1].toMap().value("id").toString(), QStringLiteral("builtin:system")); // second, after the default
        QVERIFY(M.apply(QStringLiteral("builtin:system")));
        QCOMPARE(Owner->GetName(), QStringLiteral("System colours"));
        // The wallpaper changes: the applied theme follows.
        M.SetSystemColours(DynamicColourTheme::Build(DynamicColourTheme::TonesFromSeed(QColor("#b3261e")), true));
        QCOMPARE(M.GetCurrentId(), QStringLiteral("builtin:system"));
        // Dynamic colour goes away (Android 11, a restore elsewhere): back to the default theme.
        M.SetSystemColours({});
        QCOMPARE(M.GetThemes().size(), 5);
        QCOMPARE(M.GetCurrentId(), QStringLiteral("builtin:default"));
    }

    void HapticKindsMapToAndroidConstantsWithFallbacks() {
        QCOMPARE(MobilePlatform::HapticConstant(QStringLiteral("longPress"), 34), 0);
        QCOMPARE(MobilePlatform::HapticConstant(QStringLiteral("confirm"), 34), 16);
        QCOMPARE(MobilePlatform::HapticConstant(QStringLiteral("toggleOn"), 34), 21);
        QCOMPARE(MobilePlatform::HapticConstant(QStringLiteral("segmentTick"), 34), 26);
        QCOMPARE(MobilePlatform::HapticConstant(QStringLiteral("virtualKey"), 30), 1);
        // Older systems get an older constant, never one they don't know.
        QVERIFY(MobilePlatform::HapticConstant(QStringLiteral("toggleOn"), 30) != 21);
        QVERIFY(MobilePlatform::HapticConstant(QStringLiteral("confirm"), 29) != 16);
        QCOMPARE(MobilePlatform::HapticConstant(QStringLiteral("nonsense"), 34), -1);
    }

    void MobilePlatformSimulationFeedsThemeAndColours() {
        MobilePlatform& P = MobilePlatform::Instance();
        QVERIFY(!P.IsAndroid());
        QSignalSpy Changed(&P, &MobilePlatform::changed);
        QVERIFY(P.simulate({{"reset", true}, {"insetTop", 30}, {"insetBottom", -5}, {"fontScale", 2.0}, {"animatorScale", 0}}));
        QCOMPARE(P.GetInsetTop(), 30.0);
        QCOMPARE(P.GetInsetBottom(), 0.0); // clamped
        QCOMPARE(P.GetFontScale(), 2.0);
        QVERIFY(!Theme::Instance().IsAnimationsEnabled());
        QVERIFY(Changed.count() >= 1);
        // Dynamic colour needs API 31 and a palette.
        QVERIFY(P.simulate({{"apiLevel", 30}, {"seed", "#3b6ea5"}}));
        QVERIFY(!P.IsDynamicColourAvailable());
        QVERIFY(P.simulate({{"apiLevel", 33}}));
        QVERIFY(P.IsDynamicColourAvailable());
        QVERIFY(P.simulate({{"seed", ""}}));
        QVERIFY(!P.IsDynamicColourAvailable());
        // Haptics: counted, and silent under a screen reader.
        QVERIFY(P.simulate({{"reset", true}}));
        QVERIFY(Theme::Instance().IsAnimationsEnabled());
        const int Before = P.GetHapticCount();
        QVERIFY(P.haptic(QStringLiteral("confirm")));
        QCOMPARE(P.GetHapticCount(), Before + 1);
        QVERIFY(!P.haptic(QStringLiteral("nonsense")));
        QVERIFY(P.simulate({{"screenReader", true}}));
        QVERIFY(!P.haptic(QStringLiteral("confirm")));
        QVERIFY(P.simulate({{"reset", true}}));
    }
};

QTEST_GUILESS_MAIN(AppBridgeTests)
#include "AppBridgeTests.moc"
