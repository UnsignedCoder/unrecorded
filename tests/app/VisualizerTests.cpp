// Visualizer background (UI polish 2026-11-27, ADR-0161): the AudioVisualizer model against a
// fake backend, every style's shader compiled and drawn in a real window, motion off, and (with
// YTM_SCREENSHOT_DIR set) screenshots plus frame timing on synthetic audio.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <numeric>
#include <vector>

#include <QDir>
#include <QElapsedTimer>
#include <QImage>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickView>
#include <QtQml/QQmlExtensionPlugin>
#include <QtTest>

#include "app/Public/Design/Theme.h"
#include "app/Public/Visualizer/AudioVisualizer.h"

Q_IMPORT_QML_PLUGIN(YtmDesktopPlugin)

using namespace unsignedhx;

namespace {
    /** A backend that records calls and returns whatever the test put in `Next`. */
    struct FakeBackend {
        int EnableCalls = 0;
        int DisableCalls = 0;
        int Reads = 0;
        AudioSpectrum Next;

        VisualizerBackend Make() {
            return VisualizerBackend{
                .SetEnabled = [this](const bool bOn) { ++(bOn ? EnableCalls : DisableCalls); },
                .Read =
                    [this](AudioSpectrum& Out) {
                        ++Reads;
                        Out = Next;
                        return Out.bLive;
                    },
            };
        }
    };

    /** Music-like synthetic levels: a moving spectrum with a kick every half second. */
    VisualizerBackend SyntheticMusic() {
        auto Clock = std::make_shared<QElapsedTimer>();
        Clock->start();
        return VisualizerBackend{
            .SetEnabled = [](bool) {},
            .Read =
                [Clock](AudioSpectrum& Out) {
                    const double T = static_cast<double>(Clock->elapsed()) / 1000.0;
                    const double Kick = std::exp(-std::fmod(T, 0.5) * 9.0);
                    for (std::size_t B = 0; B < AudioSpectrum::BandCount; ++B) {
                        const double Tilt = 0.75 - 0.35 * static_cast<double>(B) / AudioSpectrum::BandCount;
                        const double Wobble = 0.18 * std::sin(T * 2.1 + static_cast<double>(B) * 0.6) + 0.1 * std::sin(T * 5.3 + static_cast<double>(B) * 1.7);
                        Out.Bands[B] = static_cast<float>(std::clamp(Tilt + Wobble + (B < 6 ? 0.3 * Kick : 0.0), 0.0, 1.0));
                    }
                    Out.Rms = static_cast<float>(0.55 + 0.25 * Kick);
                    Out.Peak = static_cast<float>(0.7 + 0.3 * Kick);
                    Out.Beat = static_cast<float>(Kick);
                    Out.bLive = true;
                    Out.bPcmAvailable = true;
                    return true;
                },
        };
    }

    double Brightness(const QImage& Image) {
        double Sum = 0;
        const QImage Small = Image.scaled(64, 40);
        for (int Y = 0; Y < Small.height(); ++Y) {
            for (int X = 0; X < Small.width(); ++X) {
                Sum += qGray(Small.pixel(X, Y));
            }
        }
        return Sum / (Small.width() * Small.height());
    }

    const QByteArray Scene = QByteArrayLiteral(R"(
import QtQuick
import YtmDesktop
Rectangle {
    color: Theme.background
    property alias backdrop: bg
    QtObject { id: pal; property bool ready: true; property color dark: "#1b1630"; property color vibrant: "#c04be0"; property color muted: "#4b4466"; property color dominant: "#3c62d2" }
    VisualizerBackground { id: bg; objectName: "bg"; anchors.fill: parent; paletteSource: pal; playing: true; acrylic: false }
    // Forces frames for the baseline measurement (a 4 px, nearly invisible square turning).
    Item {
        id: ticker
        objectName: "ticker"
        property bool on: false
        Rectangle { id: spin; width: 4; height: 4; color: "#02ffffff" }
        FrameAnimation { running: ticker.on; onTriggered: spin.rotation += 1 }
    }
}
)");
} // namespace

class VisualizerTests : public QObject {
    Q_OBJECT

private slots:
    void ModelTurnsTheTapOnOnlyWhileActiveAndPublishesBands() {
        FakeBackend Fake;
        for (std::size_t B = 0; B < AudioSpectrum::BandCount; ++B) {
            Fake.Next.Bands[B] = static_cast<float>(B) / 31.0f;
        }
        Fake.Next.Rms = 0.5f;
        Fake.Next.Beat = 1.0f;
        Fake.Next.bLive = true;
        Fake.Next.bPcmAvailable = true;
        AudioVisualizer Viz(Fake.Make());
        Viz.tick();
        QCOMPARE(Fake.Reads, 0); // inactive: nothing read, nothing computed

        QSignalSpy Levels(&Viz, &AudioVisualizer::levelsChanged);
        Viz.SetActive(true);
        Viz.SetActive(true);
        QCOMPARE(Fake.EnableCalls, 1);
        Viz.tick();
        QCOMPARE(Fake.Reads, 1);
        QCOMPARE(Levels.count(), 1); // one signal per frame
        QCOMPARE(Viz.GetBand0().x(), 0.0f);
        QCOMPARE(Viz.GetBand0().y(), 1.0f / 31.0f);
        QCOMPARE(Viz.GetBand7().w(), 1.0f);
        QCOMPARE(Viz.GetRms(), 0.5);
        QCOMPARE(Viz.GetBeat(), 1.0);
        QVERIFY(Viz.IsLive());
        QVERIFY(Viz.IsPcmAvailable());
        QVERIFY(Viz.GetIdle() < 1.0); // easing toward live

        Viz.SetActive(false);
        QCOMPARE(Fake.DisableCalls, 1);
        Viz.tick();
        QCOMPARE(Fake.Reads, 1);
    }

    void IdleAndTimeFollowPlaybackAndItSettlesWhenStopped() {
        FakeBackend Fake; // not live: the fallback, or nothing playing
        AudioVisualizer Viz(Fake.Make());
        Viz.SetActive(true);
        QVERIFY(Viz.IsSettled());
        QSignalSpy Settled(&Viz, &AudioVisualizer::settledChanged);
        Viz.SetPlaying(true);
        QVERIFY(!Viz.IsSettled()); // playing: the view must tick
        for (int Frame = 0; Frame < 30; ++Frame) {
            QTest::qWait(16);
            Viz.tick();
        }
        QVERIFY(Viz.GetTime() > 0.05); // the idle motion runs while playing on the fallback
        QCOMPARE(Viz.GetIdle(), 1.0);
        QVERIFY(!Viz.IsPcmAvailable());

        Viz.SetPlaying(false);
        QElapsedTimer Wait;
        Wait.start();
        while (!Viz.IsSettled() && Wait.elapsed() < 8000) {
            QTest::qWait(16);
            Viz.tick();
        }
        QVERIFY2(Viz.IsSettled(), "comes to rest after playback stops");
        const double Still = Viz.GetTime();
        QTest::qWait(50);
        Viz.tick();
        QVERIFY(std::abs(Viz.GetTime() - Still) < 0.001);
        QVERIFY(Settled.count() >= 2);
    }

    void EngineBackendWithoutAnEngineIsEmpty() {
        const VisualizerBackend B = MakeEngineVisualizerBackend(nullptr);
        QVERIFY(!B.SetEnabled);
        QVERIFY(!B.Read);
        AudioVisualizer Viz(B); // and the model copes with it
        Viz.SetActive(true);
        Viz.tick();
        QVERIFY(!Viz.IsLive());
    }

    void EveryStyleCompilesAndDraws() {
        AudioVisualizer::SetBackendFactoryForTests(SyntheticMusic);
        QQuickView View;
        View.engine()->addImportPath(QStringLiteral("qrc:/qt/qml"));
        View.setResizeMode(QQuickView::SizeRootObjectToView);
        QQmlComponent Component(View.engine());
        Component.setData(Scene, QUrl("qrc:/viz-scene.qml"));
        QObject* Root = Component.create();
        QVERIFY2(Root, qPrintable(Component.errorString()));
        View.setContent(QUrl("qrc:/viz-scene.qml"), &Component, Root);
        View.resize(640, 400);
        View.show();
        QVERIFY(QTest::qWaitForWindowExposed(&View));
        QQuickItem* Bg = View.rootObject()->findChild<QQuickItem*>("bg");
        QVERIFY(Bg);
        QQuickItem* Fx = View.rootObject()->findChild<QQuickItem*>("visualizerShader");
        QVERIFY(Fx);
        QVERIFY(Bg->property("animating").toBool());
        for (const char* Style : {"aurora", "bars", "radial", "waves"}) {
            Bg->setProperty("style", QString::fromLatin1(Style));
            QTest::qWait(300);
            // ShaderEffect.Error (2) with a log when the .qsb is missing or doesn't match the uniforms.
            QVERIFY2(Fx->property("status").toInt() != 2, qPrintable(QStringLiteral("%1: %2").arg(QLatin1String(Style), Fx->property("log").toString())));
            const double Light = Brightness(View.grabWindow());
            qInfo("%s: status %d, brightness %.1f", Style, Fx->property("status").toInt(), Light);
            QVERIFY2(Light > 6.0, qPrintable(QStringLiteral("%1 drew nothing (%2)").arg(QLatin1String(Style)).arg(Light)));
        }
        // An unknown style (a hand-edited settings file) falls back to aurora.
        Bg->setProperty("style", QStringLiteral("../../evil"));
        QCOMPARE(Bg->property("shaderStyle").toString(), QStringLiteral("aurora"));
        // Not running (covered by Now Playing): the tap goes off and the layer is hidden.
        Bg->setProperty("running", false);
        QVERIFY(!Bg->property("animating").toBool());
        QVERIFY(!Fx->isVisible());
        AudioVisualizer::SetBackendFactoryForTests({});
    }

    void MotionOffIsAStillGradientWithTheTapOff() {
        FakeBackend Fake;
        AudioVisualizer::SetBackendFactoryForTests([&Fake] { return Fake.Make(); });
        Theme::Instance().SetSystemOverrides(true, {}); // Windows "Animation effects" off
        QQuickView View;
        View.engine()->addImportPath(QStringLiteral("qrc:/qt/qml"));
        QQmlComponent Component(View.engine());
        Component.setData(Scene, QUrl("qrc:/viz-scene.qml"));
        QObject* Root = Component.create();
        QVERIFY2(Root, qPrintable(Component.errorString()));
        View.setContent(QUrl("qrc:/viz-scene.qml"), &Component, Root);
        View.resize(400, 300);
        View.show();
        QVERIFY(QTest::qWaitForWindowExposed(&View));
        QQuickItem* Bg = View.rootObject()->findChild<QQuickItem*>("bg");
        QQuickItem* Fx = View.rootObject()->findChild<QQuickItem*>("visualizerShader");
        QVERIFY(Bg && Fx);
        QTest::qWait(200);
        QVERIFY(!Bg->property("animating").toBool());
        QVERIFY(!Fx->isVisible());
        QCOMPARE(Fake.EnableCalls, 0);
        QCOMPARE(Fake.Reads, 0);
        Theme::Instance().SetSystemOverrides(false, {});
        QTRY_VERIFY(Bg->property("animating").toBool());
        QCOMPARE(Fake.EnableCalls, 1);
        AudioVisualizer::SetBackendFactoryForTests({});
    }

    // Screenshots and frame timing, full window size, synthetic audio (YTM_SCREENSHOT_DIR).
    void ScreenshotsAndFrameTiming() {
        const QString Out = qEnvironmentVariable("YTM_SCREENSHOT_DIR");
        if (Out.isEmpty()) {
            QSKIP("set YTM_SCREENSHOT_DIR to write screenshots and measure frames");
        }
        QDir().mkpath(Out);
        AudioVisualizer::SetBackendFactoryForTests(SyntheticMusic);
        QQuickView View;
        View.engine()->addImportPath(QStringLiteral("qrc:/qt/qml"));
        View.setResizeMode(QQuickView::SizeRootObjectToView);
        QQmlComponent Component(View.engine());
        Component.setData(QByteArray(Scene).replace("acrylic: false", "acrylic: true"), QUrl("qrc:/viz-scene.qml"));
        QObject* Root = Component.create();
        QVERIFY2(Root, qPrintable(Component.errorString()));
        View.setContent(QUrl("qrc:/viz-scene.qml"), &Component, Root);
        View.resize(1280, 800);
        View.show();
        QVERIFY(QTest::qWaitForWindowExposed(&View));
        QQuickItem* Bg = View.rootObject()->findChild<QQuickItem*>("bg");
        QVERIFY(Bg);
        QObject* Ticker = View.rootObject()->findChild<QObject*>("ticker");
        QVERIFY(Ticker);
        // Frame intervals over 4 s plus the render thread's CPU time per frame (sync to render end).
        const auto Measure = [&](const QString& Label) {
            std::vector<double> Intervals;
            std::atomic<qint64> RenderNs{0};
            std::atomic<int> Renders{0};
            std::atomic<qint64> SyncStart{0};
            QElapsedTimer Clock;
            Clock.start();
            qint64 Last = -1;
            const auto Swapped = connect(&View, &QQuickWindow::frameSwapped, this, [&] {
                const qint64 Now = Clock.nsecsElapsed();
                if (Last >= 0) {
                    Intervals.push_back(static_cast<double>(Now - Last) / 1e6);
                }
                Last = Now;
            });
            const auto Before = connect(&View, &QQuickWindow::beforeSynchronizing, this, [&] { SyncStart = Clock.nsecsElapsed(); }, Qt::DirectConnection);
            const auto After = connect(
                &View, &QQuickWindow::afterRendering, this,
                [&] {
                    RenderNs += Clock.nsecsElapsed() - SyncStart.load();
                    ++Renders;
                },
                Qt::DirectConnection);
            QTest::qWait(4000);
            disconnect(Swapped);
            disconnect(Before);
            disconnect(After);
            QVERIFY(Intervals.size() > 30);
            std::sort(Intervals.begin(), Intervals.end());
            const double Mean = std::accumulate(Intervals.begin(), Intervals.end(), 0.0) / static_cast<double>(Intervals.size());
            qInfo("%s: %zu frames in 4 s, mean %.2f ms, p50 %.2f, p99 %.2f, max %.2f ms; render thread %.2f ms per frame", qPrintable(Label),
                  Intervals.size(), Mean, Intervals[Intervals.size() / 2], Intervals[Intervals.size() * 99 / 100], Intervals.back(),
                  Renders.load() > 0 ? static_cast<double>(RenderNs.load()) / 1e6 / Renders.load() : 0.0);
        };

        // Baseline: the same window with the visualizer stopped and a tiny item forcing frames.
        Bg->setProperty("running", false);
        Ticker->setProperty("on", true);
        QTest::qWait(300);
        Measure(QStringLiteral("baseline (visualizer stopped) at 1280x800"));
        Ticker->setProperty("on", false);
        Bg->setProperty("running", true);

        for (const char* Style : {"aurora", "bars", "radial", "waves"}) {
            Bg->setProperty("style", QString::fromLatin1(Style));
            QTest::qWait(500);
            QVERIFY(View.grabWindow().save(QDir(Out).filePath(QStringLiteral("visualizer-%1.png").arg(QLatin1String(Style)))));
            Bg->setProperty("acrylic", false);
            QTest::qWait(100);
            QVERIFY(View.grabWindow().save(QDir(Out).filePath(QStringLiteral("visualizer-%1-raw.png").arg(QLatin1String(Style)))));
            Bg->setProperty("acrylic", true);
            Measure(QStringLiteral("%1 at 1280x800, quarter resolution").arg(QLatin1String(Style)));
        }
        // The same at full resolution (no layer downscale), for the record.
        Theme::Instance().Load(QJsonObject{{"visualizer", QJsonObject{{"resolution", 1.0}}}});
        QTest::qWait(300);
        Measure(QStringLiteral("waves at 1280x800, full resolution"));
        Theme::Instance().Reset();
        // The per-frame C++ part: one tick (backend read + publish), measured in a loop.
        {
            AudioVisualizer Viz(SyntheticMusic());
            Viz.SetActive(true);
            QElapsedTimer Loop;
            Loop.start();
            constexpr int Ticks = 20000;
            for (int I = 0; I < Ticks; ++I) {
                Viz.tick();
            }
            qInfo("AudioVisualizer::tick with a synthetic backend: %.2f us per frame", static_cast<double>(Loop.nsecsElapsed()) / 1000.0 / Ticks);
        }
        AudioVisualizer::SetBackendFactoryForTests({});
    }
};

QTEST_MAIN(VisualizerTests)
#include "VisualizerTests.moc"
