#include "app/Public/Platform/MobilePlatform.h"

namespace unsignedhx {

namespace {
    /**
     * The desktop has no haptics and no task to move back: the phone shell runs here for the
     * preview and the tests only (ADR-0281). MobilePlatform still records what was asked for.
     */
    class DesktopMobilePlatformBackend final : public IMobilePlatformBackend {
    public:
        void PerformHaptic(int) override {}
        void MoveTaskToBack() override {}
        /** No native picker: the QML falls back to QtQuick.Dialogs' FileDialog (ADR-0318). */
        bool PickFile(const QStringList&, qint64) override { return false; }
        /** The desktop isn't an APK: About shows the release's published fingerprint instead. */
        QString SigningCertificateSha256() const override { return {}; }
        void SetKeepScreenOn(bool) override {}
        void SetObscuredTouchFilter(bool) override {}
        /** No share sheet here: callers copy the link to the clipboard instead. */
        bool Share(const QString&, const QString&, const QString&, const QString&) override { return false; }
        bool OpenSystemSettings(const QString&) override { return false; }
        bool RequestNotifications() override { return false; }
        /** The desktop's bundle is Help > Diagnostics (DiagnosticBundle), not the phone's share sheet. */
        bool ShareDiagnosticBundle() override { return false; }
        QStringList CrashReports() const override { return {}; }
    };
} // namespace

std::unique_ptr<IMobilePlatformBackend> CreateMobilePlatformBackend() {
    // Android builds use Private/Platform/Android/MobilePlatformAndroid.cpp instead (CMake, ADR-0325).
    return std::make_unique<DesktopMobilePlatformBackend>();
}

} // namespace unsignedhx
