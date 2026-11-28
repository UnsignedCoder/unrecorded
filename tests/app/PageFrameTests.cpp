// Frame evidence for cached pages (ADR-0180 to ADR-0182, ADR-0188): a real ShelfPage in a real
// window, built through an asynchronous Loader like Main.qml, with artwork from a fake "thumb"
// provider that answers after a delay (a disk-cache read and decode). Every scenario grabs the
// window frame after frame and compares consecutive frames:
//   (a) opening a cached page, then opening it again (back navigation, this session's copy);
//   (b) a background refresh with identical content (including the per-fetch `sqp`/`rs` query
//       YouTube puts on i.ytimg.com playlist thumbnails);
//   (c) a refresh with real changes (a shelf removed, one added, cards reordered, a thumbnail changed).
// With YTM_SCREENSHOT_DIR set, every frame is written there as PNG for a person to look at.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include <QDir>
#include <QElapsedTimer>
#include <QImage>
#include <QPainter>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickAsyncImageProvider>
#include <QQuickItem>
#include <QQuickView>
#include <QSet>
#include <QThreadPool>
#include <QtQml/QQmlExtensionPlugin>
#include <QtTest>

#include "app/Public/Bridge/Artwork.h"
#include "app/Public/Design/Theme.h"
#include "app/Public/Models/PageModels.h"

Q_IMPORT_QML_PLUGIN(YtmDesktopPlugin)

using namespace unsignedhx;

namespace {
    /** Requests for artwork that was requested (and so decoded) before in this run. */
    std::atomic<int> RepeatedArt{0};
    std::mutex SeenMutex;
    QSet<QString> SeenArt;

    /** Artwork after a delay, coloured by its URL, like the real provider after a disk-cache hit. */
    class SlowArtResponse final : public QQuickImageResponse {
    public:
        SlowArtResponse(const QString& Id, const QSize& Requested, std::atomic<int>& Counter) {
            ++Counter;
            {
                std::scoped_lock Lock(SeenMutex);
                if (SeenArt.contains(Id)) {
                    ++RepeatedArt;
                }
                SeenArt.insert(Id);
            }
            QThreadPool::globalInstance()->start([this, Id, Requested] {
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
                const QSize Size = Requested.isValid() && !Requested.isEmpty() ? Requested : QSize(226, 226);
                QImage Out(Size, QImage::Format_ARGB32_Premultiplied);
                const QColor Base = QColor::fromHsv(static_cast<int>(qHash(Id) % 360), 160, 200);
                Out.fill(Base);
                QPainter P(&Out);
                P.fillRect(QRect(0, 0, Size.width() / 2, Size.height() / 2), Base.darker(140));
                P.end();
                Image = Out;
                ArtMemory::Put(Id, Image); // what the real provider does after decoding
                emit finished();
            });
        }
        QQuickTextureFactory* textureFactory() const override { return QQuickTextureFactory::textureFactoryForImage(Image); }

    private:
        QImage Image;
    };

    class SlowArtProvider final : public QQuickAsyncImageProvider {
    public:
        explicit SlowArtProvider(std::atomic<int>& InCounter) : Counter(InCounter) {}
        QQuickImageResponse* requestImageResponse(const QString& Id, const QSize& Requested) override { return new SlowArtResponse(Id, Requested, Counter); }

    private:
        std::atomic<int>& Counter;
    };

    Track Song(const std::string& Id, const std::string& Title) {
        Track T;
        T.VideoId = Id;
        T.Title = Title;
        T.Artists = {{"UC1", "Artist"}};
        T.ThumbnailUrl = "https://i.ytimg.com/vi/" + Id + "/sddefault.jpg";
        T.DurationLabel = "3:30";
        T.DurationSeconds = 210;
        return T;
    }

    /** Signed per fetch on the real service: the path names the image, the query changes. */
    std::string PlaylistThumb(const std::string& Id, const int Fetch) {
        return "https://i.ytimg.com/pl_c/" + Id + "/studio_square_thumbnail.jpg?sqp=CJulotgG-" + std::to_string(Fetch) + "&rs=AMzJL3" + std::to_string(Fetch * 7919);
    }

    /** A Home the size of a real one: Quick picks, carousels of albums and playlists, a moods grid. */
    ShelfPage MakeHome(const int Fetch) {
        ShelfPage Page;
        Page.Title = "Home";
        Page.Chips = {{"Relax", "p1"}, {"Energize", "p2"}, {"Workout", "p3"}, {"Focus", "p4"}};
        Shelf Quick{.Title = "Quick picks"};
        for (int I = 0; I < 16; ++I) {
            Quick.Tracks.push_back(Song("qp" + std::to_string(1000000 + I), "Song " + std::to_string(I)));
        }
        Page.Shelves.push_back(Quick);
        for (int S = 0; S < 6; ++S) {
            Shelf Row{.Title = "Shelf " + std::to_string(S), .MoreBrowseId = "FEmore" + std::to_string(S)};
            for (int C = 0; C < 12; ++C) {
                const std::string Id = "PL" + std::to_string(S * 100 + C);
                Row.Cards.push_back(Card{.Kind = ItemKind::Playlist, .Title = "Playlist " + std::to_string(C), .Subtitle = "Playlist • Mixed",
                                         .PlaylistId = Id, .ThumbnailUrl = PlaylistThumb(Id, Fetch)});
            }
            Page.Shelves.push_back(Row);
        }
        Shelf Moods{.Title = "Moods & genres"};
        for (int M = 0; M < 10; ++M) {
            Moods.Cards.push_back(Card{.Kind = ItemKind::Mood, .Title = "Mood " + std::to_string(M), .BrowseId = "FEmusic_moods", .BrowseParams = "m" + std::to_string(M)});
        }
        Page.Shelves.push_back(Moods);
        return Page;
    }

    /** Hands each new page a ShelfPageModel wired to the fakes (Main.qml's pages create their own). */
    class Harness : public QObject {
        Q_OBJECT
    public:
        std::function<std::optional<CachedShelfPage>()> Cached;
        std::function<void(Result<ShelfPageModel::Loaded>)> Pending;
        int Requests = 0;
        ShelfPageModel* Last = nullptr;

        Q_INVOKABLE QObject* makeModel() {
            auto* Model = new ShelfPageModel(this);
            Model->SetClock([] { return qint64(100'000'000); });
            Model->SetCacheLookup([this](const QString&, const QString&) { return Cached ? Cached() : std::nullopt; });
            Model->SetLoader([this](const QString&, const QString&, const QString&, bool, std::function<void(Result<ShelfPageModel::Loaded>)> Done) {
                ++Requests;
                Pending = std::move(Done);
            });
            Model->SetBrowseId(QStringLiteral("FEmusic_home"));
            Last = Model;
            return Model;
        }
    };

    // The content Loader as Main.qml has it: asynchronous, hidden until complete (ADR-0188),
    // the page transition on load. `hideWhileBuilding: false` shows the old behaviour.
    const QByteArray Scene = QByteArrayLiteral(R"(
import QtQuick
import YtmDesktop
Rectangle {
    id: root
    width: 1100
    height: 900
    color: Theme.background
    property alias loader: pages
    property alias router: appRouter
    property bool hideWhileBuilding: true
    Router { id: appRouter }
    Component { id: home; ShelfPage { router: appRouter; source: harness.makeModel(); chipsFilterInPlace: true } }
    Loader {
        id: pages
        anchors.fill: parent
        asynchronous: true
        active: false
        visible: !root.hideWhileBuilding || status === Loader.Ready
        sourceComponent: home
        onLoaded: pageIn.restart()
        ParallelAnimation {
            id: pageIn
            NumberAnimation { target: pages.item; property: "opacity"; from: 0; to: 1; duration: Theme.motion.page; easing.type: Easing.OutCubic }
            NumberAnimation { target: pages.item; property: "x"; from: 24 * appRouter.direction; to: 0; duration: Theme.motion.page; easing.type: Easing.OutCubic }
        }
    }
}
)");

    struct Frames {
        std::vector<QImage> Shots;
        /** Changed pixels between frame I-1 and I (index 0 is 0). */
        std::vector<int> Changed;
        /** First frame grabbed with the page complete (Loader.Ready), or -1. */
        int Ready = -1;
    };

    int CountChanged(const QImage& A, const QImage& B) {
        if (A.size() != B.size()) {
            return A.width() * A.height();
        }
        int N = 0;
        for (int Y = 0; Y < A.height(); ++Y) {
            const auto* La = reinterpret_cast<const QRgb*>(A.constScanLine(Y));
            const auto* Lb = reinterpret_cast<const QRgb*>(B.constScanLine(Y));
            for (int X = 0; X < A.width(); ++X) {
                N += La[X] != Lb[X] ? 1 : 0;
            }
        }
        return N;
    }

    /** Grabs Count frames about 16 ms apart, starting now. */
    Frames Capture(QQuickView& View, const int Count, const std::function<void(int)>& Step = {}) {
        Frames Out;
        for (int I = 0; I < Count; ++I) {
            if (Step) {
                Step(I);
            }
            QTest::qWait(16);
            Out.Shots.push_back(View.grabWindow().convertToFormat(QImage::Format_ARGB32));
            Out.Changed.push_back(I == 0 ? 0 : CountChanged(Out.Shots[static_cast<std::size_t>(I) - 1], Out.Shots.back()));
        }
        return Out;
    }

    /** Opens the page and grabs frames until it is complete, then After more. */
    Frames CaptureOpen(QQuickView& View, QObject* Loader, const int After) {
        Frames Out;
        Loader->setProperty("active", true);
        for (int I = 0; I < 2000; ++I) {
            QTest::qWait(16);
            const bool bReady = Loader->property("status").toInt() == 1;
            Out.Shots.push_back(View.grabWindow().convertToFormat(QImage::Format_ARGB32));
            Out.Changed.push_back(I == 0 ? 0 : CountChanged(Out.Shots[static_cast<std::size_t>(I) - 1], Out.Shots.back()));
            if (bReady && Out.Ready < 0) {
                Out.Ready = I;
            }
            if (Out.Ready >= 0 && I - Out.Ready >= After) {
                break;
            }
        }
        return Out;
    }

    void Save(const Frames& F, const QString& Name) {
        const QString Dir = qEnvironmentVariable("YTM_SCREENSHOT_DIR");
        if (Dir.isEmpty()) {
            return;
        }
        QDir().mkpath(Dir);
        for (std::size_t I = 0; I < F.Shots.size(); ++I) {
            F.Shots[I].save(QDir(Dir).filePath(QStringLiteral("%1-%2.png").arg(Name).arg(I, 3, 10, QLatin1Char('0'))));
        }
    }

    QString Describe(const Frames& F) {
        QStringList Parts;
        for (std::size_t I = 1; I < F.Changed.size(); ++I) {
            Parts << QString::number(F.Changed[I]);
        }
        return Parts.join(QLatin1Char(' '));
    }

    /** Frames after the first that differ from their predecessor. */
    int ChangedFrames(const Frames& F, const std::size_t From = 1) {
        int N = 0;
        for (std::size_t I = std::max<std::size_t>(From, 1); I < F.Changed.size(); ++I) {
            N += F.Changed[I] > 0 ? 1 : 0;
        }
        return N;
    }
} // namespace

class PageFrameTests : public QObject {
    Q_OBJECT

    std::atomic<int> ArtRequests{0};

    struct Rig {
        Harness H;
        QQuickView View;
        QObject* Root = nullptr;
        QObject* Loader = nullptr;
    };

    std::unique_ptr<Rig> MakeRig(std::atomic<int>& Counter) {
        auto R = std::make_unique<Rig>();
        R->View.engine()->addImportPath(QStringLiteral("qrc:/qt/qml"));
        R->View.engine()->addImageProvider(QStringLiteral("thumb"), new SlowArtProvider(Counter));
        R->View.engine()->addImageProvider(QStringLiteral("thumbmem"), new ArtMemoryProvider());
        R->View.rootContext()->setContextProperty(QStringLiteral("harness"), &R->H);
        R->View.setResizeMode(QQuickView::SizeRootObjectToView);
        QQmlComponent Component(R->View.engine());
        Component.setData(Scene, QUrl("qrc:/page-frames.qml"));
        R->Root = Component.create();
        if (!R->Root) {
            qWarning("%s", qPrintable(Component.errorString()));
            return nullptr;
        }
        R->View.setContent(QUrl("qrc:/page-frames.qml"), &Component, R->Root);
        R->View.resize(1100, 900);
        R->View.show();
        R->Loader = R->Root->property("loader").value<QObject*>();
        return R;
    }

private slots:
    void initTestCase() {
        Theme::Instance().SetSystemOverrides(true, {}); // motion off: every intended animation is instant
    }
    void cleanupTestCase() { Theme::Instance().SetSystemOverrides(false, {}); }

    void ArtMemoryKeepsRecentImagesWithinItsBound() {
        ArtMemory::Clear();
        const QString Url = QStringLiteral("https://i.ytimg.com/vi/abc/sddefault.jpg");
        const QString Async = ThumbnailImageProvider::SourceFor(Url, 120);
        QCOMPARE(ArtMemoryProvider::SourceFor(Url, 120), Async); // not decoded yet: the provider
        QVERIFY(ArtMemoryProvider::SourceFor(QString(), 120).isEmpty());
        QImage Picture(120, 120, QImage::Format_ARGB32_Premultiplied);
        Picture.fill(Qt::red);
        const QString Id = Async.mid(QStringLiteral("image://thumb/").size());
        ArtMemory::Put(Id, Picture);
        ArtMemory::Put(QStringLiteral("x"), QImage()); // null: ignored
        QVERIFY(!ArtMemory::Contains(QStringLiteral("x")));
        QCOMPARE(ArtMemoryProvider::SourceFor(Url, 120), QStringLiteral("image://thumbmem/") + Id);
        ArtMemoryProvider Provider;
        QSize Size;
        QCOMPARE(Provider.requestImage(Id, &Size, QSize(120, 120)).pixelColor(5, 5), QColor(Qt::red));
        QCOMPARE(Size, QSize(120, 120));
        QVERIFY(Provider.requestImage(QStringLiteral("missing"), &Size, {}).isNull()); // a miss: Artwork falls back
        // Bounded: 1 MB images, more than fit; the oldest go, the newest stay.
        QImage Big(512, 512, QImage::Format_ARGB32_Premultiplied);
        Big.fill(Qt::blue);
        for (int I = 0; I < 100; ++I) {
            ArtMemory::Put(QStringLiteral("big%1").arg(I), Big);
        }
        QVERIFY(ArtMemory::Bytes() <= ArtMemory::MaxBytes);
        QVERIFY(ArtMemory::Contains(QStringLiteral("big99")));
        QVERIFY(!ArtMemory::Contains(QStringLiteral("big0")));
        ArtMemory::Clear();
        QCOMPARE(ArtMemory::Bytes(), qsizetype(0));
    }

    void Scenarios() {
        ShelfPageModel::ClearMemory();
        ArtMemory::Clear();
        auto R = MakeRig(ArtRequests);
        QVERIFY(R);
        const bool bBefore = qEnvironmentVariableIsSet("YTM_FRAMES_OLD_LOADER");
        R->Root->setProperty("hideWhileBuilding", !bBefore);
        QVERIFY(QTest::qWaitForWindowExposed(&R->View));
        int Fetch = 1;
        R->H.Cached = [&] { return std::optional<CachedShelfPage>(CachedShelfPage{MakeHome(Fetch), 100'000'000 - 10 * 60 * 1000}); };

        // (a1) First open of a cached page in this run: the rows are there on the first frame shown;
        // artwork never decoded in this run arrives from the provider.
        const Frames A1 = CaptureOpen(R->View, R->Loader, 40);
        Save(A1, QStringLiteral("a1-first-open"));
        qInfo("FRAMES a1 first open: ready at frame %d; changes per frame: %s", A1.Ready, qPrintable(Describe(A1)));
        QVERIFY(A1.Ready >= 0);
        QVERIFY(R->H.Pending); // a stale copy asks once in the background
        if (!bBefore) {
            // Nothing of the page before it is complete: every frame until then is the empty window.
            for (int I = 1; I < A1.Ready; ++I) {
                QVERIFY2(A1.Changed[static_cast<std::size_t>(I)] == 0, qPrintable(QStringLiteral("frame %1 showed a half-built page").arg(I)));
            }
        }

        // (b) The background refresh answers with the same page; the playlist thumbnails' signed
        // query changed, as it does on every fetch from the real service.
        QTest::qWait(500);
        const int ArtBefore = ArtRequests.load();
        Fetch = 2;
        const Frames B = Capture(R->View, 30, [&](int I) {
            if (I == 2) {
                R->H.Pending(ShelfPageModel::Loaded{MakeHome(2), std::nullopt});
            }
        });
        Save(B, QStringLiteral("b-identical-refresh"));
        const int ArtB = ArtRequests.load() - ArtBefore;
        qInfo("FRAMES b identical refresh: %d changed frames, %d artwork requests; changes per frame: %s", ChangedFrames(B), ArtB, qPrintable(Describe(B)));

        // (a2) Leave and come back (back navigation): built again from this session's copy, with
        // its scroll position and the artwork decoded before.
        QQuickItem* Page = R->Loader->property("item").value<QQuickItem*>();
        QVERIFY(Page);
        Page->setProperty("contentY", 600);
        QTest::qWait(300);
        R->Loader->setProperty("active", false);
        QTest::qWait(100);
        R->Root->property("router").value<QObject*>()->setProperty("direction", -1);
        const int ArtBeforeBack = ArtRequests.load();
        const int RepeatedBeforeBack = RepeatedArt.load();
        const Frames A2 = CaptureOpen(R->View, R->Loader, 40);
        Save(A2, QStringLiteral("a2-back"));
        const int ArtA2 = ArtRequests.load() - ArtBeforeBack;
        const int RepeatedA2 = RepeatedArt.load() - RepeatedBeforeBack;
        Page = R->Loader->property("item").value<QQuickItem*>();
        qInfo("FRAMES a2 back: ready at frame %d, %d changed frames after it, %d artwork requests (%d for artwork seen before), contentY %.0f; changes per frame: %s", A2.Ready,
              ChangedFrames(A2, static_cast<std::size_t>(A2.Ready) + 1), ArtA2, RepeatedA2, Page ? Page->property("contentY").toDouble() : -1.0, qPrintable(Describe(A2)));

        // (c) A refresh with real changes: a shelf goes, one arrives, two cards swap, one thumbnail changes.
        R->H.Pending = {};
        QMetaObject::invokeMethod(R->H.Last, "reload");
        QVERIFY(R->H.Pending);
        ShelfPage Changed = MakeHome(3);
        Changed.Shelves.erase(Changed.Shelves.begin() + 3); // "Shelf 2" goes (below the fold after the scroll)
        Changed.Shelves.insert(Changed.Shelves.begin() + 2, Shelf{.Title = "Brand new", .Cards = {Card{.Kind = ItemKind::Album, .Title = "New", .BrowseId = "MPREb_new", .ThumbnailUrl = "https://lh3.googleusercontent.com/new=w226-h226"}}});
        std::swap(Changed.Shelves[1].Cards[0], Changed.Shelves[1].Cards[1]);
        Changed.Shelves[1].Cards[3].ThumbnailUrl = "https://lh3.googleusercontent.com/other=w226-h226";
        const int ArtBeforeC = ArtRequests.load();
        const Frames C = Capture(R->View, 30, [&](int I) {
            if (I == 2) {
                R->H.Pending(ShelfPageModel::Loaded{Changed, std::nullopt});
            }
        });
        Save(C, QStringLiteral("c-real-changes"));
        const int ArtC = ArtRequests.load() - ArtBeforeC;
        qInfo("FRAMES c real changes: %d changed frames, %d artwork requests; changes per frame: %s", ChangedFrames(C), ArtC, qPrintable(Describe(C)));

        if (bBefore) {
            return; // evidence only
        }
        // The bar (ADR-0188), with motion off so that every intended animation is instant:
        QCOMPARE(ChangedFrames(B), 0); // an identical refresh changes no pixel
        QCOMPARE(ArtB, 0);             // and loads no artwork
        QCOMPARE(ChangedFrames(A2, static_cast<std::size_t>(A2.Ready) + 1), 0); // the page comes back complete on its first frame
        QCOMPARE(RepeatedA2, 0); // artwork seen before comes from memory (a card first scrolled into view may still load)
        QVERIFY(Page && qAbs(Page->property("contentY").toDouble() - 600) < 1); // where it was left
        QVERIFY(A2.Changed[static_cast<std::size_t>(A2.Ready)] > 0);         // (it did appear on that frame)
        QCOMPARE(ArtC, 2); // only the two new images load; the cards that stayed keep theirs
    }
};

QTEST_MAIN(PageFrameTests)
#include "PageFrameTests.moc"
