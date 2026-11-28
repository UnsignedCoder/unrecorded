#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QtQml/QQmlExtensionPlugin>

#include "app/Public/Bridge/Artwork.h"
#include "app/Public/Bridge/BridgeSupport.h"
#include "app/Public/Bridge/SettingsBridge.h"
#include "app/Public/Design/SkinManager.h"
#include "app/Public/Design/Theme.h"
#include "app/Public/Design/ThemeManager.h"
#include "app/Public/Platform/LaunchArguments.h"
#include "app/Public/Platform/WindowsIntegration.h"
#include "app/Public/Shell/ExternalUrlGuard.h"
#include "engine/Public/Core/LogCategories.h"
#include "app/Public/Shell/StartupIncubation.h"
#include "app/Public/Shell/StartupInfo.h"
#include "app/Public/Shell/UiStallWatchdog.h"
#include "engine/Public/Core/CrashReporter.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/ProcessHardening.h"
#include "engine/Public/Core/Settings.h"
#include "engine/Public/Core/Version.h"

#include <QIcon>
#include <QTimer>
#include <atomic>
#include <future>
#include <thread>
#include <memory>
#include <optional>
#include <QQuickWindow>

#ifdef Q_OS_WIN
#include <windows.h>
#include <shellapi.h>
#include <shobjidl_core.h>

#include "app/Public/Platform/Win/SingleInstance.h"
#endif

// The UI lives in the static QML module "YtmDesktop" (ytm_ui); static plugins are imported explicitly.
Q_IMPORT_QML_PLUGIN(YtmDesktopPlugin)

using namespace unsignedhx;

namespace {
    /** Qt's own messages (QML errors, binding loops, plugin failures) into our log, under LogUI. */
    void RouteQtMessages(QtMsgType Type, const QMessageLogContext& Context, const QString& Message) {
        const std::string Text = Message.toStdString();
        const char* Where = Context.file ? Context.file : "";
        switch (Type) {
            case QtDebugMsg: YTM_LOG(LogUI, Debug, "{} {}", Text, Where); break;
            case QtInfoMsg: YTM_LOG(LogUI, Info, "{}", Text); break;
            case QtWarningMsg: YTM_LOG(LogUI, Warning, "{}", Text); break;
            case QtCriticalMsg: YTM_LOG(LogUI, Error, "{}", Text); break;
            case QtFatalMsg: YTM_LOG(LogUI, Critical, "{}", Text); break;
        }
    }

    /** argv[1..] as UTF-16 (CommandLineToArgvW; main's char** is in the ANSI code page). */
    QStringList OwnArguments() {
        QStringList Out;
#ifdef Q_OS_WIN
        int Count = 0;
        LPWSTR* Words = CommandLineToArgvW(GetCommandLineW(), &Count);
        for (int I = 1; Words && I < Count; ++I) {
            Out << QString::fromWCharArray(Words[I]);
        }
        LocalFree(Words);
#endif
        return Out;
    }
} // namespace

/**
 * Application entry point.
 *
 * Startup order matters: paths first (everything else writes to disk), then the
 * single-instance check (a second launch forwards its link and exits), then logging, then Qt. Later phases insert Settings, the engine and the warm-start library load
 * between logging and the QML load.
 */
int main(int ArgCount, char* Args[]) {
    HardenProcess();
#ifdef Q_OS_WIN
    // The same id as the installer's Start-menu shortcut (tools/installer/Unrecorded.iss), so the
    // taskbar button, pinning and notifications belong to that shortcut (9.10.2).
    SetCurrentProcessExplicitAppUserModelID(L"Unsignedhx.Unrecorded");
#endif

    const Result<void> PathsReady = Paths::Initialise();

    // Our own arguments (9.5): a closed grammar; anything unexpected is ignored as a whole.
    LaunchArguments Launch;
    std::string LaunchProblem; // logged once the log file is open
    if (Result<LaunchArguments> Parsed = LaunchArguments::Parse(OwnArguments()); Parsed) {
        Launch = *Parsed;
    } else {
        LaunchProblem = Parsed.error().Message;
    }
#ifdef Q_OS_WIN
    // One instance per user session: a second launch hands its link to the first and exits.
    // Scoped to the data folder too, so a test run with its own YTM_DESKTOP_HOME doesn't hand
    // its links to the user's everyday instance (and vice versa).
    const std::wstring InstanceId = L"Unrecorded." + std::to_wstring(qHash(QString::fromStdWString(Paths::GetDataDir().wstring()).toLower()));
    std::unique_ptr<SingleInstance> Primary;
    if (Result<SingleInstance::Role> Role = SingleInstance::Claim(InstanceId, Primary); Role && *Role == SingleInstance::Role::Secondary) {
        const QByteArray Payload = WindowsIntegration::EncodeForward(Launch);
        if (Result<void> Sent = SingleInstance::Forward(InstanceId, Payload.toStdString()); !Sent) {
            YTM_LOG(LogPlatform, Warning, "Couldn't reach the running instance: {}", Sent.error().ToString());
        }
        return 0;
    } else if (!Role) {
        YTM_LOG(LogPlatform, Warning, "Single-instance check failed, starting anyway: {}", Role.error().ToString());
    }
#endif
    // Logging starts only in the instance that stays: a second launch must not reopen (and
    // truncate) the running instance's log file.
    if (PathsReady) {
        Logger::GetLogger().EnableFileOutput(Paths::GetLogsDir());
        CrashReporter::Install(Paths::GetLogsDir()); // crash-<time>.txt with a symbolized stack (9.9)
    } else {
        YTM_LOG(LogCore, Error, "{}", PathsReady.error().ToString());
    }
    YTM_LOG(LogCore, Info, "Unrecorded {} starting", BuildVersion);
    for (const std::string& Line : Paths::GetMigrationReport()) {
        YTM_LOG(LogCore, Info, "Data folder: {}", Line); // the ytm-desktop -> Unrecorded rename (9.11.4)
    }
    if (!LaunchProblem.empty()) {
        YTM_LOG(LogPlatform, Warning, "Ignoring the command line: {}", LaunchProblem);
    }
    if (!Launch.Url.isEmpty() || Launch.bAutostart) {
        YTM_LOG(LogPlatform, Info, "Launched with {}", Launch.bAutostart ? "--autostart" : "--url");
    }
    WindowsIntegration::SetLaunchArguments(Launch);

    // Qt only ever sees the program name. Qt parses its own switches out of argv
    // (-platformpluginpath, -platform, -qmljsdebugger, ...), and once a URL/protocol handler
    // exists an attacker-shaped link could smuggle them in (the CVE-2019-1636 pattern).
    // Our own arguments are parsed separately (LaunchArguments, above).
    (void)ArgCount;
    int QtArgCount = 1;
    char* QtArgs[] = {Args[0], nullptr};
    qInstallMessageHandler(&RouteQtMessages);

    // The engine is Qt-free, so it starts on a worker thread while Qt initialises: opening the
    // TPM-wrapped secrets (cookies.bin, the cache key; ~90 ms each, ADR-0140) and the rest of
    // Engine::Create overlap QGuiApplication and the window setup instead of delaying the first
    // frame (9.7.1). It starts its network work (account, backend choice) in the background.
    // Settings page values that only apply at startup (quality, device, exclusive, cache size),
    // plus per-category log levels (7.12). A corrupt file is quarantined by Load: defaults then.
    EngineOptions Options;
    {
        Settings Store;
        (void)Store.Load(Paths::GetSettingsFile());
        SettingsBridge::ApplyToEngineOptions(Store, Options);
        SettingsBridge::ApplyLogLevels(Store);
        // The window shows before the engine (and with it AppSettings and Desktop) exists
        // (ADR-0210), so whether it starts hidden in the tray is decided here, by Desktop's rule (9.6).
        StartupInfo::SetLaunchStartsHidden(Launch.bAutostart && Store.Get<bool>("windows.close_to_tray", false));
    }
    // Measurements only (docs/PERFORMANCE.md "Visualizer"): YTM_DEV_NATIVE_ONLY=1 keeps the native
    // backend signed out (about a minute per track, ADR-0017) instead of the fallback player.
    // Development builds only: release builds compile it out (ADR-0161), because signed out or
    // free, the fallback player is what keeps "free accounts get ads" (ADR-0017, §8.1).
#if !defined(YTM_RELEASE_BUILD_FLAG)
    if (qEnvironmentVariableIntValue("YTM_DEV_NATIVE_ONLY") == 1) {
        Options.bAllowFallback = false;
    }
#endif
    std::future<Result<std::unique_ptr<Engine>>> EngineStart = std::async(std::launch::async, [Options] { return Engine::Create(Options); });
    // The URL protocols registered on this machine (a few hundred registry keys: 30 to 2500 ms,
    // ADR-0210) are read on a worker too; the guard takes them over before the shell exists.
    std::future<QStringList> RegisteredSchemes = std::async(std::launch::async, [] { return ExternalUrlGuard::RegisteredSchemes(); });

    QGuiApplication App(QtArgCount, QtArgs);
    // Logs the GUI thread's stack whenever it stops processing events for > 250 ms.
    // YTM_NO_STALL_WATCHDOG=1 turns it off (memory and startup measurements, 9.7).
    std::optional<UiStallWatchdog> StallWatchdog;
    if (qEnvironmentVariableIntValue("YTM_NO_STALL_WATCHDOG") != 1) {
        StallWatchdog.emplace();
    }
    QGuiApplication::setApplicationName("Unrecorded");
    QGuiApplication::setApplicationVersion(QString::fromUtf8(BuildVersion));
    {
        // The window icon from PNGs (Qt's built-in decoder; the .ico decoder plugin isn't shipped).
        QIcon WindowIcon;
        for (const int Size : {16, 20, 24, 32, 40, 48, 64}) {
            WindowIcon.addFile(QStringLiteral(":/qt/qml/YtmDesktop/resources/brand/tray-%1.png").arg(Size), QSize(Size, Size));
        }
        WindowIcon.addFile(QStringLiteral(":/qt/qml/YtmDesktop/resources/brand/icon-256.png"), QSize(256, 256));
        QGuiApplication::setWindowIcon(WindowIcon);
    }
    QGuiApplication::setOrganizationName("unsignedhx");

    int ExitCode = 0;
    // Owns the engine; filled when the worker joins (inside the scope) and outlives every QML object.
    std::unique_ptr<Engine> EngineHolder;
    {
        const QString AppDir = QCoreApplication::applicationDirPath();
        const QString SkinsDir = QString::fromStdWString(Paths::GetSkinsDir().wstring());
        // Every Qt.openUrlExternally / QDesktopServices::openUrl goes through this allowlist
        // (ms-msdt:, search-ms:, UNC file:, drive-letter "schemes" never reach ShellExecute).
        // Declared before Qml so it outlives every QML object.
        ExternalUrlGuard UrlGuard;
        UrlGuard.AllowLocalFolder(SkinsDir); // "Open skins folder"
        UrlGuard.AllowLocalFolder(QString::fromStdWString(Paths::GetLogsDir().wstring())); // Settings > "Open logs folder"
        // The fixed list now; the registry's schemes join before any QML that can open a link
        // exists (AttachEngine, below). The window and the startup animation open none.
        UrlGuard.Install(ExternalUrlGuard::BaseSchemes());

        // Scoped so QML (and every bridge subscription) is gone before the engine shuts down.
        QQmlApplicationEngine Qml;
        // Imports only from qrc: and the app folder; QML plugins only next to their qmldir.
        SkinManager::HardenEngine(Qml, AppDir);
        QObject::connect(&Qml, &QQmlApplicationEngine::objectCreationFailed, &App,
                         [] {
                             YTM_LOG(LogUI, Critical, "Main.qml failed to load");
                             QCoreApplication::exit(1);
                         },
                         Qt::QueuedConnection);
        // QML gets no network at all (skins are code; our UI needs none): plan 6.7.4.
        static OfflineQmlNetworkFactory NoNetwork; // must outlive Qml
        Qml.setNetworkAccessManagerFactory(&NoNetwork);
        // ...and no file: loads outside the app folder and the *active* skin's folder, never UNC (NTLM leak).
        static SafeUrlInterceptor SafeUrls({AppDir}, SkinsDir);
        Qml.addUrlInterceptor(&SafeUrls);
        // The shell is created in slices between the startup animation's frames, then the
        // window's own controller takes over (ADR-0210). Installed before the window exists.
        StartupIncubation Incubation;
        Qml.setIncubationController(&Incubation);
        // Nothing below reads the engine: the window and its startup animation come up while
        // Engine::Create (started on a worker before QGuiApplication) is still running (ADR-0210).
        ThemeManager::create(&Qml, nullptr); // restores the saved theme before the first frame
        {
            // The animation speed and switch (ADR-0150) also before the first frame: the startup
            // animation isn't created at all when animation is off.
            Settings UiStore;
            (void)UiStore.Load(Paths::GetSettingsFile());
            SettingsBridge::ApplyToTheme(UiStore, Theme::Instance());
        }
        SkinManager* Skins = SkinManager::create(&Qml, nullptr);
        Skins->SetUrlInterceptor(&SafeUrls);
        Skins->RestoreSaved(); // only skins the user trusted, with unchanged content
        Qml.addImageProvider(QStringLiteral("thumb"), new ThumbnailImageProvider()); // owned by Qml
        Qml.addImageProvider(QStringLiteral("thumbmem"), new ArtMemoryProvider());   // decoded this session (ADR-0188)
        Qml.loadFromModule("YtmDesktop", "Main");
        auto* MainWindow = Qml.rootObjects().isEmpty() ? nullptr : qobject_cast<QQuickWindow*>(Qml.rootObjects().first());
        auto* Startup = Qml.singletonInstance<StartupInfo*>("YtmDesktop", "Startup");
        // 9.7.1: time from process creation to the first frame on screen: the window with the
        // startup animation (ADR-0210). Logged once; docs/PERFORMANCE.md reads it from the log.
        // Emitted on the render thread: only the atomic flag and the logger are touched there.
        if (MainWindow) {
            auto bLogged = std::make_shared<std::atomic<bool>>(false);
            QObject::connect(MainWindow, &QQuickWindow::frameSwapped, MainWindow, [bLogged] {
                if (bLogged->exchange(true)) {
                    return;
                }
                YTM_LOG(LogUI, Info, "First frame {} ms after process start", StartupInfo::MsSinceProcessStart());
            }, Qt::DirectConnection);
        }
        // Once the first page is complete, pages are incubated by the window again (ADR-0039).
        if (Startup) {
            QObject::connect(Startup, &StartupInfo::shellReady, &Incubation, [&Incubation, MainWindow] { Incubation.HandOver(MainWindow); });
        }

        // The engine joins when Engine::Create is done (a waiter thread posts to the GUI thread):
        // AppContext gets it, the shell is created (Startup.engineReady), and the Windows
        // integration attaches to the window. Every engine reader is created after this point.
        const auto AttachEngine = [&] {
            Result<std::unique_ptr<Engine>> Core = EngineStart.get();
            if (!Core) {
                YTM_LOG(LogCore, Critical, "Engine failed to start: {}", Core.error().ToString());
                QCoreApplication::exit(1);
                return;
            }
            EngineHolder = std::move(*Core);
            AppContext::SetEngine(EngineHolder.get());
            YTM_LOG(LogUI, Info, "Engine attached {} ms after process start", StartupInfo::MsSinceProcessStart());
            YTM_LOG(LogUI, Info, "External URL guard covers {} schemes", UrlGuard.Install(RegisteredSchemes.get()));
            // Phase 9: SMTC, tray, taskbar, hotkeys, links, Discord, all on the main window.
            // The assistant's tools: AssistantBridge::create attaches the `Ai` singleton's
            // ToolRegistry (the one ConsentGate, ADR-0122). Never build a second registry here.
            auto* Desktop = Qml.singletonInstance<WindowsIntegration*>("YtmDesktop", "Desktop");
            if (Desktop && MainWindow) {
                Desktop->Attach(MainWindow);
#ifdef Q_OS_WIN
                if (Primary) {
                    // The listener thread hands messages over; ReceiveForwarded posts to the GUI thread.
                    if (Result<void> Listening = Primary->Listen([Desktop](std::string Message) { Desktop->ReceiveForwarded(QByteArray::fromStdString(Message)); });
                        !Listening) {
                        YTM_LOG(LogPlatform, Warning, "Second launches can't reach us: {}", Listening.error().ToString());
                    }
                }
#endif
            }
            if (Startup) {
                Startup->SetEngineReady(); // Main.qml creates the shell from here
            }
        };
        std::jthread EngineWaiter([&EngineStart, &App, &AttachEngine] {
            EngineStart.wait();
            QMetaObject::invokeMethod(&App, AttachEngine, Qt::QueuedConnection);
        });
#ifdef Q_OS_WIN
        // 9.7.2: minimised or hidden in the tray nothing is drawn, so drop the scene graph's
        // caches (glyphs, textures, unused pipelines) and hand the idle pages back to Windows.
        // Playback runs on its own threads and is unaffected; restoring pages things back in.
        if (MainWindow) {
            QObject::connect(MainWindow, &QWindow::visibilityChanged, MainWindow, [MainWindow](const QWindow::Visibility State) {
                if (State != QWindow::Minimized && State != QWindow::Hidden) {
                    return;
                }
                MainWindow->releaseResources();
                QTimer::singleShot(1500, MainWindow, [] { SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1)); });
            });
        }
#endif
        ExitCode = QGuiApplication::exec();
#ifdef Q_OS_WIN
        Primary.reset(); // stop the listener before the integration goes away with QML
#endif
        EngineWaiter.join(); // returns once Engine::Create has; a posted AttachEngine that never ran is dropped
        if (!EngineHolder && EngineStart.valid()) {
            // Quit before the engine was attached: it is shut down below like any other.
            if (Result<std::unique_ptr<Engine>> Late = EngineStart.get(); Late) {
                EngineHolder = std::move(*Late);
            }
        }
    }
    AppContext::SetEngine(nullptr);
    EngineHolder.reset();
    YTM_LOG(LogCore, Info, "Unrecorded exiting with code {}", ExitCode);
    return ExitCode;
}
