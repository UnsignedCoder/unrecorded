#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtQml/QQmlContext>
#include <QtQml/QQmlEngine>
#include <QtQml/QQmlExtensionPlugin>
#include <QtQuickTest/quicktest.h>

#include "app/Public/Design/SkinManager.h"
#include "app/Public/Design/Theme.h"
#include "app/Public/Models/PageFixtures.h"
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

/**
 * `ytmFixtures` in every test: made-up shelf pages, search results and suggestions for the real
 * page models (ADR-0300). There is no engine here, so installed fixtures answer instead of
 * "no engine". Call clear() in cleanupTestCase: one process runs every tst_*.qml.
 */
class FixtureHook : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    /** Installs tests/fixtures/mobile/pages.json, with Overrides' keys replacing its own (delayMs, fail, cached, ...). */
    Q_INVOKABLE bool install(const QVariantMap& Overrides = {}) {
        QFile File(QStringLiteral(YTM_MOBILE_FIXTURES));
        if (!File.open(QIODevice::ReadOnly)) {
            return false;
        }
        QJsonObject Document = QJsonDocument::fromJson(File.readAll()).object();
        for (auto It = Overrides.constBegin(); It != Overrides.constEnd(); ++It) {
            Document.insert(It.key(), QJsonValue::fromVariant(It.value()));
        }
        unsignedhx::PageFixtures::Install(Document);
        return !Document.isEmpty();
    }
    Q_INVOKABLE void clear() { unsignedhx::PageFixtures::Clear(); }
    /** Page, search and suggestion requests answered since install(). */
    Q_INVOKABLE int requestCount() const { return unsignedhx::PageFixtures::RequestCount(); }
    /** The phone's theme defaults (system font, Material motion) or the desktop's; restore with false. */
    Q_INVOKABLE void setMobileTheme(bool bMobile) {
        unsignedhx::Theme::Instance().SetFormFactor(bMobile ? unsignedhx::Theme::FormFactor::Mobile : unsignedhx::Theme::FormFactor::Desktop);
    }
};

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
        Engine->rootContext()->setContextProperty(QStringLiteral("ytmFixtures"), new FixtureHook(Engine));
    }
};

QUICK_TEST_MAIN_WITH_SETUP(ytm_qml, Setup)
#include "QuickTestMain.moc"
