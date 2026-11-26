#include <QBuffer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QtTest>

#include "app/Public/Bridge/Artwork.h"
#include "app/Public/Bridge/BridgeSupport.h"
#include "app/Public/Bridge/PlayerBridge.h"
#include "app/Public/Design/Theme.h"
#include "app/Public/Models/PageModels.h"
#include "engine/Public/Library/LibraryCache.h"
#include "engine/Public/Queue/QueueModel.h"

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
        Theme T;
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
};

QTEST_GUILESS_MAIN(AppBridgeTests)
#include "AppBridgeTests.moc"
