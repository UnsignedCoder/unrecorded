// Android only, linked into native executables run with adb shell (tests, ytm-cli), never into
// the app. AMediaCodec talks to the Codec2 service over binder, and on API 37 (AIDL Codec2) the
// component returns its output through binder callbacks: a process with no binder thread pool
// fills a few buffers and then waits forever (seen on the API 37 emulator, not on API 30). App
// processes get the pool from the Android runtime; a bare executable has to start it itself.
//
// ABinderProcess_startThreadPool is in libbinder_ndk.so on every device since API 29 but not in
// the NDK's headers or stub library (it is a platform/APEX API), so it is looked up at run time.
// If the lookup fails nothing happens, and the encoder tests time out exactly as before.

#include <dlfcn.h>

#include <cstdint>

namespace {
    /** @brief Starts the process's binder thread pool once, at static initialisation. */
    struct BinderThreadPoolStarter {
        BinderThreadPoolStarter() {
            void* Library = dlopen("libbinder_ndk.so", RTLD_NOW | RTLD_LOCAL);
            if (!Library) {
                return;
            }
            using SetMaxFn = bool (*)(std::uint32_t);
            using StartFn = void (*)();
            if (const auto SetMax = reinterpret_cast<SetMaxFn>(dlsym(Library, "ABinderProcess_setThreadPoolMaxThreadCount"))) {
                SetMax(2);
            }
            if (const auto Start = reinterpret_cast<StartFn>(dlsym(Library, "ABinderProcess_startThreadPool"))) {
                Start();
            }
            // The library stays loaded for the life of the process (the pool's threads run in it).
        }
    };

    /** The one instance; its constructor runs before main(). */
    [[maybe_unused]] const BinderThreadPoolStarter GStarter;
} // namespace
