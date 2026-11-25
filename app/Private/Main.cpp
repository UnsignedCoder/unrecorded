#include <QGuiApplication>
#include <QQmlApplicationEngine>

#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/Version.h"

using namespace unsignedhx;

/**
 * Application entry point.
 *
 * Startup order matters: paths first (everything else writes to disk), then logging,
 * then Qt. Later phases insert Settings, the engine and the warm-start library load
 * between logging and the QML load.
 */
int main(int ArgCount, char* Args[]) {
    if (const Result<void> PathsReady = Paths::Initialise(); PathsReady) {
        Logger::GetLogger().EnableFileOutput(Paths::GetLogsDir());
    }
    YTM_LOG(LogCore, Info, "ytm-desktop {} starting", EngineVersion);

    QGuiApplication App(ArgCount, Args);
    QGuiApplication::setApplicationName("YTM Desktop");
    QGuiApplication::setOrganizationName("unsignedhx");

    QQmlApplicationEngine Engine;
    QObject::connect(&Engine, &QQmlApplicationEngine::objectCreationFailed, &App,
                     [] {
                         YTM_LOG(LogUI, Critical, "Main.qml failed to load");
                         QCoreApplication::exit(1);
                     },
                     Qt::QueuedConnection);
    Engine.loadFromModule("YtmDesktop", "Main");

    const int ExitCode = QGuiApplication::exec();
    YTM_LOG(LogCore, Info, "ytm-desktop exiting with code {}", ExitCode);
    return ExitCode;
}
