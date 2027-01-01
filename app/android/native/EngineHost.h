#pragma once
// EngineHost: the process-wide owner of the engine on Android (ADR-0253, ADR-0286). It lives in
// libytm_engine.so, which UnrecordedApplication loads before any activity or service exists, so
// its state outlives MainActivity and Qt's main(). The Qt UI library links to this library and
// reaches the same instance through EngineHost::Get().
//
// Since 14.3 it owns the Engine (created on first use by the media service or the UI) and the
// output gate: the native player opens its AAudio stream only while PlaybackService is in the
// foreground (ADR-0331).

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>

#include "engine/Public/Core/Result.h"

#define YTM_HOST_API __attribute__((visibility("default")))

namespace unsignedhx {
class Engine;
struct EngineOptions;
} // namespace unsignedhx

namespace unsignedhx::android {

/** The host's view of the process, for logs and the lifetime checks (tools/android/spike-lifetime.ps1). */
struct HostStatus {
    std::int32_t Pid = 0;
    std::int64_t CreatedAtMs = 0;   ///< CLOCK_MONOTONIC when this instance was built
    std::int32_t MainEntries = 0;   ///< how many times Qt's main() started in this process
    std::int32_t MainExits = 0;     ///< how many of those runs returned
    bool bEngine = false;           ///< the Engine exists
    bool bPlaying = false;          ///< the engine is playing or loading
    bool bForeground = false;       ///< PlaybackService is in the foreground (the output gate is open)
    bool bFixtures = false;         ///< debug fixture mode (offline, local tracks only)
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

    /**
     * The process's engine, created on the first call with these options and the Android host
     * (GetAndroidHost); later calls return the same engine and ignore their options. Blocks while
     * another thread is creating it. The engine lives until the process dies, so the UI and the
     * playback service share one (ADR-0253, ADR-0326). Whatever the options, the host adds the
     * output gate (ADR-0331) and, in fixture mode, the offline host (ADR-0334). A failed creation
     * is returned and retried by the next call.
     */
    Result<Engine*> AcquireEngine(const EngineOptions& Options);
    /**
     * The engine, created with default options if nothing in the process made it yet (the media
     * service started before any UI); null if creation failed (logged).
     */
    Engine* EnsureEngine();
    /** The engine if it exists, else null (never creates it). */
    Engine* GetEngine() const;

    /**
     * Debug builds only (ADR-0334): before the Engine exists, seals locally made test tracks into
     * the audio cache, seeds their artwork into the thumbnail cache, and makes this and every later
     * process run the engine offline with a dead proxy, so nothing can reach YouTube. Returns
     * false in release builds, or once the Engine exists.
     * @param bDownloads Download fixtures instead (ROADMAP 14.7.2): the engine sees the real network
     *        state, still behind the dead proxy, and downloads come from a slow in-process source.
     */
    bool EnableFixtures(bool bDownloads = false);
    /** This build can run fixture mode (a debug build). */
    bool FixturesAvailable() const;
    /** Debug builds only: replaces the queue with the fixture tracks and plays from the first. */
    bool PlayFixtures();

    /** Debug builds only: queues the fixture downloads (after EnableFixtures(true)). */
    bool QueueFixtureDownloads();
    /** Debug builds only, in fixture mode: the "Download on Wi-Fi only" setting, for the emulator checks. */
    void SetFixtureWifiOnly(bool bWifiOnly);

    /** Called once with the engine right after it is created (DownloadJni.cpp sets it). */
    void SetEngineReady(std::function<void(Engine&)> Ready);

    /** PlaybackService reports whether it is in the foreground (opens or closes the output gate). */
    void SetForeground(bool bForeground);
    /**
     * The output gate (EngineOptions::OutputGate): true at once while foreground; otherwise asks
     * the service to start (the requester) and waits up to Timeout for it.
     */
    bool WaitForForeground(std::chrono::milliseconds Timeout);
    /** How the gate asks Kotlin for the service (PlaybackJni.cpp sets it). */
    void SetForegroundRequester(std::function<void()> Requester);

    HostStatus Status() const;
    std::string StatusLine() const;

private:
    EngineHost();
    struct State;
    State* S;
};

} // namespace unsignedhx::android
