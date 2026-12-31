// Unrecorded for Android: Qt's main(). QtActivity starts it on the Qt thread; the engine is not
// owned here but by EngineHost in libytm_engine.so (ADR-0253), so a second run of main() in the
// same process finds the engine as the first run left it.

#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QTimer>

#include "app/android/native/EngineHost.h"
#include "app/android/ui/AndroidLinks.h"
#include "app/android/ui/DiagnosticsUi.h"
#include "app/Public/Platform/LinkInbox.h"

using unsignedhx::android::EngineHost;

/** Exposes the host's status line to the placeholder page. */
class HostStatusModel : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString line READ Line NOTIFY Changed)
    Q_PROPERTY(int run MEMBER Run CONSTANT)

public:
    explicit HostStatusModel(const int InRun) : Run(InRun) {
        auto* Timer = new QTimer(this);
        connect(Timer, &QTimer::timeout, this, &HostStatusModel::Changed);
        Timer->start(1000);
    }
    QString Line() const { return QString::fromStdString(EngineHost::Get().StatusLine()); }

signals:
    void Changed();

private:
    int Run = 0;
};

/** Loads the placeholder page and runs the event loop; tells the host about each run. */
int main(int Argc, char* Argv[]) {
    EngineHost& Host = EngineHost::Get();
    Host.Attach("activity");
    const int Run = Host.NoteMainEntered();

    int Code = 0;
    {
        QGuiApplication App(Argc, Argv);
        HostStatusModel Status(Run);
        QQmlApplicationEngine Engine;
        Engine.rootContext()->setContextProperty("hostStatus", &Status);
        // Links and shared text from intents (14.2.4); the placeholder page shows what arrived.
        Engine.rootContext()->setContextProperty("linkInbox", &unsignedhx::LinkInbox::Instance());
        unsignedhx::android::DiagnosticsUi Diagnostics;
        Engine.rootContext()->setContextProperty("diagnostics", &Diagnostics);
        unsignedhx::android::InstallLinkIntake();
        QObject::connect(&Engine, &QQmlApplicationEngine::objectCreationFailed, &App, [] { QCoreApplication::exit(1); },
                         Qt::QueuedConnection);
        Engine.loadFromModule("Unrecorded", "Main");
        Code = QGuiApplication::exec();
    }
    Host.NoteMainExited();
    return Code;
}

#include "main.moc"
