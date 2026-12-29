#include <QtCore/QDir>
#include <QtQml/QQmlContext>
#include <QtQml/QQmlEngine>
#include <QtQml/QQmlExtensionPlugin>
#include <QtQuickTest/quicktest.h>

#include "app/Public/Design/SkinManager.h"
#include "tests/common/TestTempDir.h"
#ifdef _WIN32
#include <crtdbg.h>
#include <cstdlib>
#include <windows.h>
#endif

// The UI is a static QML module; Quick Test must import its plugin explicitly.
Q_IMPORT_QML_PLUGIN(YtmDesktopPlugin)

namespace {
    /** Unattended runs (ctest, CI) must fail fast: no CRT assert/abort dialogs waiting for a click. */
    [[maybe_unused]] const bool NoErrorDialogs = [] {
#ifdef _WIN32
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
        _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
        _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
        return true;
    }();
} // namespace

/** Runs tests/qml/tst_*.qml against the real YtmDesktop module (no engine: bridges run in no-engine mode). */
class Setup : public QObject {
    Q_OBJECT
public slots:
    void qmlEngineAvailable(QQmlEngine* Engine) {
        Engine->addImportPath(QStringLiteral("qrc:/qt/qml"));
        // The same import/plugin path lockdown as the app (M6): the tests prove QtQuick and our
        // module still resolve from qrc: and the deployed app folder alone.
        unsignedhx::SkinManager::HardenEngine(*Engine, QCoreApplication::applicationDirPath());        // Tests that take screenshots (tst_connect.qml, tst_migrate.qml) save them to ytmShotsDir:
        // YTM_SHOTS_DIR when set (to keep them), else this process's own temp folder
        // (tests/common/TestTempDir.h), removed with the test home at exit. Never a fixed path.
        QString Shots = qEnvironmentVariable("YTM_SHOTS_DIR");
        if (Shots.isEmpty()) {
            Shots = QString::fromStdWString(unsignedhx::Testing::TestTempDir("qml-shots").wstring());
        }
        QDir().mkpath(Shots);
        Engine->rootContext()->setContextProperty(QStringLiteral("ytmShotsDir"), QDir::fromNativeSeparators(Shots));
    }
};

QUICK_TEST_MAIN_WITH_SETUP(ytm_qml, Setup)
#include "QuickTestMain.moc"
