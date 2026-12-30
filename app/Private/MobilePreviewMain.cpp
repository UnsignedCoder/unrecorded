// The phone shell in a phone-sized desktop window (14.5, ADR-0285). A development tool for
// trying the mobile UI and taking its screenshots before there is an Android build: it is not
// built in release builds and never packaged. It runs on made-up content without the engine, in a
// throwaway profile under %TEMP% (never the user's): MDemoContent and MDemoPlayer for the shell,
// and tests/fixtures/mobile/pages.json (PageFixtures, ADR-0300) for the real page models of Home,
// Search, Explore and Charts. Nothing goes to the network.
//
//   ytm-mobile-preview [--width 412] [--height 915] [--theme default] [--light] [--seed #6750a4]
//                      [--font-scale 1.0] [--insets 24,48,0,0] [--api 34] [--screen-reader]
//                      [--scenario home] [--shot out.png]
//
// --shot renders the window once the scenario has settled, saves it as PNG and quits.

#include <QCommandLineParser>
#include <QDir>
#include <QGuiApplication>
#include <QImage>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTimer>
#include <QtQml/QQmlExtensionPlugin>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>

#include "app/Public/Bridge/Artwork.h"
#include "app/Public/Design/SkinManager.h"
#include "app/Public/Design/Theme.h"
#include "app/Public/Design/ThemeManager.h"
#include "app/Public/Models/PageFixtures.h"
#include "app/Public/Models/SearchModels.h"
#include "app/Public/Platform/MobilePlatform.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/ProcessHardening.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

Q_IMPORT_QML_PLUGIN(YtmDesktopPlugin)

using namespace unsignedhx;

namespace {
    /** A throwaway profile: the preview may save a theme choice, never into the real profile. */
    void UsePreviewProfile() {
#ifdef Q_OS_WIN
        if (GetEnvironmentVariableW(L"YTM_DESKTOP_HOME", nullptr, 0) > 0) {
            return; // a deliberate choice by the caller (a test home)
        }
        const QString Home = QDir::toNativeSeparators(QDir::tempPath() + QStringLiteral("/unrecorded-mobile-preview"));
        QDir().mkpath(Home);
        SetEnvironmentVariableW(L"YTM_DESKTOP_HOME", reinterpret_cast<const wchar_t*>(Home.utf16()));
#endif
    }

    /** "a,b,c,d" → four clamped dp values (top, bottom, left, right). */
    QVariantMap ParseInsets(const QString& Text) {
        const QStringList Parts = Text.split(QLatin1Char(','));
        QVariantMap Out;
        const char* Keys[] = {"insetTop", "insetBottom", "insetLeft", "insetRight"};
        for (int I = 0; I < 4 && I < Parts.size(); ++I) {
            bool bOk = false;
            const double Value = Parts[I].trimmed().toDouble(&bOk);
            if (bOk) {
                Out.insert(QLatin1String(Keys[I]), std::clamp(Value, 0.0, 200.0));
            }
        }
        return Out;
    }
    /** Qt's messages (QML errors) to stderr: a GUI-subsystem exe has no console of its own. */
    void ToStderr(QtMsgType, const QMessageLogContext&, const QString& Message) {
        std::fputs(qPrintable(Message + QLatin1Char('\n')), stderr);
        std::fflush(stderr);
    }

    /** --shot: saves the window when the scenario says it has settled, then quits. */
    class ShotTaker final : public QObject {
        Q_OBJECT
    public:
        ShotTaker(QQuickWindow* InWindow, QString InFile) : Window(InWindow), File(std::move(InFile)) {}
    public slots:
        void Take() {
            const QImage Image = Window->grabWindow();
            const bool bSaved = !Image.isNull() && Image.save(File, "PNG");
            if (!bSaved) {
                qWarning("Could not save %s", qPrintable(File));
            }
            // Leave without tearing the scene down: a shot can land while a shelf list is still
            // incubating delegates (a background refresh arriving), and destroying the engine
            // then crashes inside Qt. Pending settings writes (recent searches) finish first.
            SearchSuggestionsModel::WaitForWrites();
            std::fflush(stdout);
            std::fflush(stderr);
            std::_Exit(bSaved ? 0 : 3);
        }
    private:
        QQuickWindow* Window;
        QString File;
    };
} // namespace

int main(int Argc, char* Argv[]) {
    HardenProcess();
    qInstallMessageHandler(ToStderr);
    UsePreviewProfile();
    if (!Paths::Initialise()) {
        qWarning("Could not set up the preview profile");
        return 1;
    }

    // The threaded render loop paces animations (and QML timers) by the display's vsync, which
    // stalls while the window is covered or on a locked session: a --shot run would never
    // settle. The basic loop keeps time without it.
    if (!qEnvironmentVariableIsSet("QSG_RENDER_LOOP")) {
        qputenv("QSG_RENDER_LOOP", "basic");
    }
    QGuiApplication App(Argc, Argv);
    QGuiApplication::setApplicationName(QStringLiteral("Unrecorded mobile preview"));

    QCommandLineParser Parser;
    Parser.setApplicationDescription(QStringLiteral("The Unrecorded phone UI in a desktop window (development tool)."));
    Parser.addHelpOption();
    const QCommandLineOption Width({QStringLiteral("width")}, QStringLiteral("Window width in dp."), QStringLiteral("dp"), QStringLiteral("412"));
    const QCommandLineOption Height({QStringLiteral("height")}, QStringLiteral("Window height in dp."), QStringLiteral("dp"), QStringLiteral("915"));
    const QCommandLineOption ThemeId({QStringLiteral("theme")}, QStringLiteral("default, amoled, nord, catppuccin_mocha or system."), QStringLiteral("id"), QStringLiteral("default"));
    const QCommandLineOption Light({QStringLiteral("light")}, QStringLiteral("The system is in light mode (System colours)."));
    const QCommandLineOption Seed({QStringLiteral("seed")}, QStringLiteral("Wallpaper seed colour for the simulated dynamic colours."), QStringLiteral("#rrggbb"), QStringLiteral("#6750a4"));
    const QCommandLineOption FontScale({QStringLiteral("font-scale")}, QStringLiteral("System font scale (1.0 to 2.0)."), QStringLiteral("scale"), QStringLiteral("1.0"));
    const QCommandLineOption Insets({QStringLiteral("insets")}, QStringLiteral("System insets top,bottom,left,right in dp."), QStringLiteral("t,b,l,r"), QStringLiteral("24,24,0,0"));
    const QCommandLineOption Api({QStringLiteral("api")}, QStringLiteral("Android API level to simulate (30 hides System colours)."), QStringLiteral("level"), QStringLiteral("34"));
    const QCommandLineOption ScreenReader({QStringLiteral("screen-reader")}, QStringLiteral("Simulate TalkBack being on."));
    const QCommandLineOption Scenario({QStringLiteral("scenario")}, QStringLiteral("What to show: home, scrolled, home-chip, search, search-typing, search-results, search-filtered, search-none, charts, moods, library, detail, playlist, settings, account, themes, context, nowplaying, nowplaying-plain, queue, queue-undo, lyrics, lyrics-plain, librarygrid, librarysongs, librarysort, downloads, newplaylist, album, playlistedit, playlistscrolled, artist, artistscrolled, seeall, addtoplaylist, settings-data, settings-appearance, settings-account, settings-playback, choice, confirm, themes-page, history, liner, about, offline, snackbar."),
                                      QStringLiteral("name"), QStringLiteral("home"));
    const QCommandLineOption Shot({QStringLiteral("shot")}, QStringLiteral("Save a PNG of the settled window and quit."), QStringLiteral("file"));
    Parser.addOptions({Width, Height, ThemeId, Light, Seed, FontScale, Insets, Api, ScreenReader, Scenario, Shot});
    Parser.process(App);

    Theme::Instance().SetFormFactor(Theme::FormFactor::Mobile);

    QVariantMap System = ParseInsets(Parser.value(Insets));
    System.insert(QStringLiteral("fontScale"), std::clamp(Parser.value(FontScale).toDouble(), 0.85, 2.0));
    System.insert(QStringLiteral("apiLevel"), std::clamp(Parser.value(Api).toInt(), 30, 40));
    System.insert(QStringLiteral("darkMode"), !Parser.isSet(Light));
    System.insert(QStringLiteral("seed"), Parser.value(Seed));
    System.insert(QStringLiteral("screenReader"), Parser.isSet(ScreenReader));

    // No engine, no network: the real page models read made-up pages instead (ADR-0300).
    if (!PageFixtures::InstallFile(QStringLiteral(":/mobile-preview/pages.json"))) {
        qWarning("Could not read the preview's fixture pages");
    }

    QQmlApplicationEngine Qml;
    SkinManager::HardenEngine(Qml, QCoreApplication::applicationDirPath());
    Qml.addImageProvider(QStringLiteral("thumb"), new ThumbnailImageProvider());
    Qml.addImageProvider(QStringLiteral("thumbmem"), new ArtMemoryProvider());
    MobilePlatform::create(&Qml, nullptr)->simulate(System);
    ThemeManager* Themes = ThemeManager::create(&Qml, nullptr);
    const QString Wanted = Parser.value(ThemeId);
    if (!Themes->apply(Wanted.startsWith(QStringLiteral("builtin:")) || Wanted.startsWith(QStringLiteral("user:")) ? Wanted : QStringLiteral("builtin:") + Wanted)) {
        qWarning("Unknown theme %s (System colours need --api 31 or later)", qPrintable(Wanted));
    }

    Qml.setInitialProperties({{QStringLiteral("width"), std::clamp(Parser.value(Width).toInt(), 280, 2560)},
                              {QStringLiteral("height"), std::clamp(Parser.value(Height).toInt(), 280, 2560)},
                              {QStringLiteral("scenario"), Parser.value(Scenario)}});
    Qml.loadFromModule("YtmDesktop", "MobilePreview");
    if (Qml.rootObjects().isEmpty()) {
        return 1;
    }
    auto* Window = qobject_cast<QQuickWindow*>(Qml.rootObjects().first());
    if (!Window) {
        return 1;
    }

    std::unique_ptr<ShotTaker> Taker;
    if (Parser.isSet(Shot)) {
        Taker = std::make_unique<ShotTaker>(Window, Parser.value(Shot));
        QObject::connect(Window, SIGNAL(scenarioSettled()), Taker.get(), SLOT(Take()), Qt::QueuedConnection);
        QTimer::singleShot(20000, &App, [] { QCoreApplication::exit(2); }); // a scenario that never settles
    }
    return QGuiApplication::exec();
}

#include "MobilePreviewMain.moc"
