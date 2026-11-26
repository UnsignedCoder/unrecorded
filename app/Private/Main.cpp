#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QtQml/QQmlExtensionPlugin>

#include "app/Public/Bridge/Artwork.h"
#include "app/Public/Bridge/BridgeSupport.h"
#include "app/Public/Design/SkinManager.h"
#include "app/Public/Design/ThemeManager.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/ProcessHardening.h"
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
    QGuiApplication::setApplicationName("YTM Desktop");
    QGuiApplication::setOrganizationName("unsignedhx");

    // The engine first: QML's singletons and models read it through AppContext. It starts its
    // network work (account, backend choice) in the background, so this returns quickly.
    Result<std::unique_ptr<Engine>> Core = Engine::Create();
    if (!Core) {
        YTM_LOG(LogCore, Critical, "Engine failed to start: {}", Core.error().ToString());
        return 1;
    }
    AppContext::SetEngine(Core->get());

    int ExitCode = 0;
    {
        // Scoped so QML (and every bridge subscription) is gone before the engine shuts down.
        QQmlApplicationEngine Qml;
        QObject::connect(&Qml, &QQmlApplicationEngine::objectCreationFailed, &App,
                         [] {
                             YTM_LOG(LogUI, Critical, "Main.qml failed to load");
                             QCoreApplication::exit(1);
                         },
                         Qt::QueuedConnection);
        // QML gets no network at all (skins are code; our UI needs none): plan 6.7.4.
        static OfflineQmlNetworkFactory NoNetwork; // must outlive Qml
        Qml.setNetworkAccessManagerFactory(&NoNetwork);
        // ...and no file: loads outside the app and skins folders, never UNC (NTLM leak).
        static SafeUrlInterceptor SafeUrls({QCoreApplication::applicationDirPath(), QString::fromStdWString(Paths::GetSkinsDir().wstring())});
        Qml.addUrlInterceptor(&SafeUrls);
        ThemeManager::create(&Qml, nullptr); // restores the saved theme before the first frame
        SkinManager::create(&Qml, nullptr)->RestoreSaved(); // only skins the user trusted
        Qml.addImageProvider(QStringLiteral("thumb"), new ThumbnailImageProvider()); // owned by Qml
        Qml.loadFromModule("YtmDesktop", "Main");
        ExitCode = QGuiApplication::exec();
    }
    AppContext::SetEngine(nullptr);
    Core->reset();
    YTM_LOG(LogCore, Info, "ytm-desktop exiting with code {}", ExitCode);
    return ExitCode;
}
