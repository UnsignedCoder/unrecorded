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
    };
} // namespace

std::unique_ptr<IMobilePlatformBackend> CreateMobilePlatformBackend() {
    // TODO(14.3/14.5.0): Private/Platform/Android/MobilePlatformAndroid.cpp calls the JNI
    // AndroidUi (View.performHapticFeedback, Activity.moveTaskToBack); pick it in CMake for Android.
    return std::make_unique<DesktopMobilePlatformBackend>();
}

} // namespace unsignedhx
