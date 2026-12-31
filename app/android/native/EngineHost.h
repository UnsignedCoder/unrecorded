#pragma once
// EngineHost: the process-wide owner of the engine on Android (ADR-0253, ADR-0286). It lives in
// libytm_engine.so, which UnrecordedApplication loads before any activity or service exists, so
// its state outlives MainActivity and Qt's main(). The Qt UI library links to this library and
// reaches the same instance through EngineHost::Get().

#include <cstdint>
#include <string>

#include "engine/Public/Core/Result.h"

#define YTM_HOST_API __attribute__((visibility("default")))

namespace unsignedhx {
class Engine;
struct EngineOptions;
} // namespace unsignedhx

namespace unsignedhx::android {

/** What the 14.2.0 spike and the diagnostics read back: the host's view of the process. */
struct HostStatus {
    std::int32_t Pid = 0;
    std::int64_t CreatedAtMs = 0;   ///< CLOCK_MONOTONIC when this instance was built
    std::int32_t MainEntries = 0;   ///< how many times Qt's main() started in this process
    std::int32_t MainExits = 0;     ///< how many of those runs returned
    bool bToneRunning = false;
    std::string StartedBy;          ///< "application", "activity", "service" or "" (first Attach caller)
};

class YTM_HOST_API EngineHost {
public:
    /** The one instance, created on first use; never destroyed before the process exits. */
    static EngineHost& Get();

    /** Called by UnrecordedApplication.onCreate with the app's directories (no trailing slash). */
    void InitialiseDirs(const std::string& FilesDir, const std::string& NoBackupDir, const std::string& CacheDir);

    /** Notes who reached the host first ("activity", "service"...); later callers don't change it. */
    void Attach(const char* Who);

    /** Qt's main() calls these around its event loop. Returns the run number (1 for the first). */
    int NoteMainEntered();
    void NoteMainExited();

    /** The spike's stand-in for playback: a quiet 440 Hz tone through AAudio, owned by the host. */
    bool StartTone();
    void StopTone();

    /**
     * The process's engine, created on the first call with these options and the Android host
     * (GetAndroidHost); later calls return the same engine and ignore their options. Blocks while
     * another thread is creating it. The engine lives until the process dies, so the UI and the
     * playback service share one (ADR-0253, ADR-0326). A failed creation is returned and retried
     * by the next call.
     */
    Result<Engine*> AcquireEngine(const EngineOptions& Options);

    /** The engine if AcquireEngine has created it, else null. */
    Engine* GetEngine() const;

    HostStatus Status() const;
    std::string StatusLine() const;

private:
    EngineHost();
    struct State;
    State* S;
};

} // namespace unsignedhx::android
