#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QtQml/QQmlExtensionPlugin>

#include "app/Public/Bridge/Artwork.h"
#include "app/Public/Bridge/BridgeSupport.h"
#include "app/Public/Bridge/SettingsBridge.h"
#include "app/Public/Design/SkinManager.h"
#include "app/Public/Design/ThemeManager.h"
#include "app/Public/Shell/ExternalUrlGuard.h"
#include "engine/Public/Core/LogCategories.h"
#include "app/Public/Shell/UiStallWatchdog.h"
#include "engine/Public/Core/CrashReporter.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/ProcessHardening.h"
#include "engine/Public/Core/Settings.h"
#include "engine/Public/Core/Version.h"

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
} // namespace

/**
 * Application entry point.
 *
 * Startup order matters: paths first (everything else writes to disk), then logging,
 * then Qt. Later phases insert Settings, the engine and the warm-start library load
 * between logging and the QML load.
 */
int main(int ArgCount, char* Args[]) {
    HardenProcess();

    if (const Result<void> PathsReady = Paths::Initialise(); PathsReady) {
        Logger::GetLogger().EnableFileOutput(Paths::GetLogsDir());
        CrashReporter::Install(Paths::GetLogsDir()); // crash-<time>.txt with a symbolized stack (9.9)
    } else {
        YTM_LOG(LogCore, Error, "{}", PathsReady.error().ToString());
    }
    YTM_LOG(LogCore, Info, "ytm-desktop {} starting", EngineVersion);

    // Qt only ever sees the program name. Qt parses its own switches out of argv
    // (-platformpluginpath, -platform, -qmljsdebugger, ...), and once a URL/protocol handler
    // exists an attacker-shaped link could smuggle them in (the CVE-2019-1636 pattern).
    // Our own arguments are parsed separately (Phase 9).
    (void)ArgCount;
    int QtArgCount = 1;
    char* QtArgs[] = {Args[0], nullptr};
    qInstallMessageHandler(&RouteQtMessages);
    QGuiApplication App(QtArgCount, QtArgs);
    // Logs the GUI thread's stack whenever it stops processing events for > 250 ms.
    const UiStallWatchdog StallWatchdog;
    QGuiApplication::setApplicationName("YTM Desktop");
    QGuiApplication::setOrganizationName("unsignedhx");

    // The engine first: QML's singletons and models read it through AppContext. It starts its
    // network work (account, backend choice) in the background, so this returns quickly.
    // Settings page values that only apply at startup (quality, device, exclusive, cache size),
    // plus per-category log levels (7.12). A corrupt file is quarantined by Load: defaults then.
    EngineOptions Options;
    {
        Settings Store;
        (void)Store.Load(Paths::GetSettingsFile());
        SettingsBridge::ApplyToEngineOptions(Store, Options);
        SettingsBridge::ApplyLogLevels(Store);
    }
    Result<std::unique_ptr<Engine>> Core = Engine::Create(Options);
    if (!Core) {
        YTM_LOG(LogCore, Critical, "Engine failed to start: {}", Core.error().ToString());
        return 1;
    }
    AppContext::SetEngine(Core->get());

    int ExitCode = 0;
    {
        const QString AppDir = QCoreApplication::applicationDirPath();
        const QString SkinsDir = QString::fromStdWString(Paths::GetSkinsDir().wstring());
        // Every Qt.openUrlExternally / QDesktopServices::openUrl goes through this allowlist
        // (ms-msdt:, search-ms:, UNC file:, drive-letter "schemes" never reach ShellExecute).
        // Declared before Qml so it outlives every QML object.
        ExternalUrlGuard UrlGuard;
        UrlGuard.AllowLocalFolder(SkinsDir); // "Open skins folder"
        UrlGuard.AllowLocalFolder(QString::fromStdWString(Paths::GetLogsDir().wstring())); // Settings > "Open logs folder"
        YTM_LOG(LogUI, Info, "External URL guard covers {} schemes", UrlGuard.Install());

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
        ThemeManager::create(&Qml, nullptr); // restores the saved theme before the first frame
        SkinManager* Skins = SkinManager::create(&Qml, nullptr);
        Skins->SetUrlInterceptor(&SafeUrls);
        Skins->RestoreSaved(); // only skins the user trusted, with unchanged content
        Qml.addImageProvider(QStringLiteral("thumb"), new ThumbnailImageProvider()); // owned by Qml
        Qml.loadFromModule("YtmDesktop", "Main");
        ExitCode = QGuiApplication::exec();
    }
    AppContext::SetEngine(nullptr);
    Core->reset();
    YTM_LOG(LogCore, Info, "ytm-desktop exiting with code {}", ExitCode);
    return ExitCode;
}
