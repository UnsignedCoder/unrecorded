// app-android-hello: proves the Android toolchain (ROADMAP 14.0). No engine code.

#include <QGuiApplication>
#include <QQmlApplicationEngine>

/** Loads the AndroidHello QML module and runs the event loop. */
int main(int Argc, char* Argv[]) {
    QGuiApplication App(Argc, Argv);
    QQmlApplicationEngine Engine;
    QObject::connect(&Engine, &QQmlApplicationEngine::objectCreationFailed, &App, [] { QCoreApplication::exit(1); },
                     Qt::QueuedConnection);
    Engine.loadFromModule("AndroidHello", "Main");
    return QGuiApplication::exec();
}
