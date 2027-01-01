// Unrecorded for Android: Qt's main() (ADR-0326). QtActivity starts it on the Qt thread. It is the
// desktop's startup (app/Private/Main.cpp, ADR-0210) in its phone form: the window and the
// startup animation first, over the system splash, which is handed over on the first frame
// (ADR-0328); the engine joins when it is ready. The engine is not owned here but by EngineHost in
// libytm_engine.so (ADR-0253): it outlives this UI, and the rest of the process (the playback
// service) reaches the same one. Qt can't re-enter main(); a new UI restarts the process (ADR-0292).

#include <QCoreApplication>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QtQml/QQmlExtensionPlugin>

#include <atomic>
#include <future>
#include <memory>
#include <thread>

#include "app/Public/Bridge/Artwork.h"
#include "app/Public/Bridge/BridgeSupport.h"
#include "app/Public/Bridge/SettingsBridge.h"
#include "app/Public/Design/SkinManager.h"
#include "app/Public/Design/Theme.h"
#include "app/Public/Design/ThemeManager.h"
#include "app/Public/Platform/MobilePlatform.h"
#include "app/Public/Shell/StartupIncubation.h"
#include "app/Public/Shell/StartupInfo.h"
#include "app/android/native/EngineHost.h"
#include "app/android/ui/AndroidLinks.h"
#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/Settings.h"
#include "engine/Public/Core/Version.h"

Q_IMPORT_QML_PLUGIN(YtmDesktopPlugin)

using namespace unsignedhx;
using unsignedhx::android::EngineHost;

/**
 * The phone app's entry point. Paths are already set (UnrecordedApplication called
 * EngineHost::InitialiseDirs before any activity existed).
 */
int main(int Argc, char* Argv[]) {
    EngineHost& Host = EngineHost::Get();
    Host.Attach("activity");
    const int Run = Host.NoteMainEntered();
    if (Run == 1) {
        Logger::GetLogger().EnableFileOutput(Paths::GetLogsDir());
        YTM_LOG(LogCore, Info, "Unrecorded {} starting (Android)", BuildVersion);
    }

    // The engine starts on a worker while Qt and the window come up (ADR-0210). Startup-only
    // settings apply when it is created; if something else in the process created it first, this
    // gets that one.
    EngineOptions Options;
    Settings Store;
    (void)Store.Load(Paths::GetSettingsFile());
    SettingsBridge::ApplyToEngineOptions(Store, Options);
    SettingsBridge::ApplyLogLevels(Store);
    std::future<Result<Engine*>> EngineStart = std::async(std::launch::async, [Options] { return EngineHost::Get().AcquireEngine(Options); });

    int ExitCode = 0;
    {
        QGuiApplication App(Argc, Argv);
        QGuiApplication::setApplicationName(QStringLiteral("Unrecorded"));
        QGuiApplication::setApplicationVersion(QString::fromUtf8(BuildVersion));
        QGuiApplication::setOrganizationName(QStringLiteral("unsignedhx"));
        Theme::Instance().SetFormFactor(Theme::FormFactor::Mobile);
        // Links and shared text from intents (14.2.4, ADR-0320): the ones that started the app wait
        // in LinkInbox (part of ytm_ui) until the shell's MLinkIntake says it is ready.
        if (!android::InstallLinkIntake()) {
            YTM_LOG(LogUI, Warning, "Link intake not bound: links arrive at the next start");
        }

        QQmlApplicationEngine Qml;
        QObject::connect(&Qml, &QQmlApplicationEngine::objectCreationFailed, &App,
                         [] {
                             YTM_LOG(LogUI, Critical, "MMain.qml failed to load");
                             QCoreApplication::exit(1);
                         },
                         Qt::QueuedConnection);
        // QML gets no network at all (6.7.4). The import paths stay Qt's own: on Android they are
        // inside the signed APK, not a folder another user could write (SkinManager::HardenEngine
        // guards the desktop's), and the phone has no skins.
        static OfflineQmlNetworkFactory NoNetwork; // must outlive Qml
        Qml.setNetworkAccessManagerFactory(&NoNetwork);
        StartupIncubation Incubation;
        Qml.setIncubationController(&Incubation);
        // Before the first frame, without the engine: the system state (insets, font and animator
        // scales, dark mode, dynamic colour) from AndroidUi, then the saved theme and motion settings.
        MobilePlatform::create(&Qml, nullptr);
        ThemeManager::create(&Qml, nullptr);
        SettingsBridge::ApplyToTheme(Store, Theme::Instance());
        Qml.addImageProvider(QStringLiteral("thumb"), new ThumbnailImageProvider()); // owned by Qml
        Qml.addImageProvider(QStringLiteral("thumbmem"), new ArtMemoryProvider());
        Qml.loadFromModule("YtmDesktop", "MMain");
        auto* Window = Qml.rootObjects().isEmpty() ? nullptr : qobject_cast<QQuickWindow*>(Qml.rootObjects().first());
        auto* Startup = Qml.singletonInstance<StartupInfo*>("YtmDesktop", "Startup");

        // The first frame is on screen: the system splash goes (ADR-0328). frameSwapped comes on
        // the render thread; the hand-over runs on the GUI thread.
        if (Window) {
            auto bSwapped = std::make_shared<std::atomic<bool>>(false);
            QObject::connect(Window, &QQuickWindow::frameSwapped, Window, [bSwapped, &App] {
                if (bSwapped->exchange(true)) {
                    return;
                }
                QMetaObject::invokeMethod(&App, [] {
                    YTM_LOG(LogUI, Info, "First frame {} ms after process start", StartupInfo::MsSinceProcessStart());
                    QNativeInterface::QAndroidApplication::hideSplashScreen(200);
                }, Qt::QueuedConnection);
            }, Qt::DirectConnection);
        } else {
            QNativeInterface::QAndroidApplication::hideSplashScreen(); // nothing to wait for
        }
        if (Startup) {
            QObject::connect(Startup, &StartupInfo::shellReady, &Incubation, [&Incubation, Window] { Incubation.HandOver(Window); });
        }

        const auto AttachEngine = [&] {
            Result<Engine*> Core = EngineStart.get();
            if (!Core) {
                YTM_LOG(LogCore, Critical, "Engine failed to start: {}", Core.error().ToString());
                QCoreApplication::exit(1);
                return;
            }
            AppContext::SetEngine(*Core);
            YTM_LOG(LogUI, Info, "Engine attached {} ms after process start", StartupInfo::MsSinceProcessStart());
            if (Startup) {
                Startup->SetEngineReady(); // MMain.qml creates the app from here
            }
        };
        std::jthread EngineWaiter([&EngineStart, &App, &AttachEngine] {
            EngineStart.wait();
            QMetaObject::invokeMethod(&App, AttachEngine, Qt::QueuedConnection);
        });
        ExitCode = QGuiApplication::exec();
        EngineWaiter.join();
    }
    // The engine stays with EngineHost until the process ends (ADR-0253); only the UI is gone.
    AppContext::SetEngine(nullptr);
    Host.NoteMainExited();
    return ExitCode;
}
