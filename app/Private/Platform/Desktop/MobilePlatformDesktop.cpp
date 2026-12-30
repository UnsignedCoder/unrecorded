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
    };
} // namespace

std::unique_ptr<IMobilePlatformBackend> CreateMobilePlatformBackend() {
    // TODO(14.3/14.5.0): Private/Platform/Android/MobilePlatformAndroid.cpp calls the JNI
    // AndroidUi (View.performHapticFeedback, Activity.moveTaskToBack, ACTION_OPEN_DOCUMENT copied
    // into the cache, PackageManager signing info); pick it in CMake for Android.
    return std::make_unique<DesktopMobilePlatformBackend>();
}

} // namespace unsignedhx
