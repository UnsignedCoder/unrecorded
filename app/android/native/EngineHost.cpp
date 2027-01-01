// EngineHost (ADR-0253, ADR-0286, ADR-0331): see EngineHost.h.

#include "app/android/native/EngineHost.h"

#include <android/log.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>

#include "app/android/native/AndroidHost.h"
#include "app/android/native/NetworkPolicyFile.h"
#include "app/android/native/PlaybackFixtures.h"
#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Core/Logger.h"
#include "engine/Public/Core/Paths.h"

namespace unsignedhx::android {
namespace {

constexpr const char* Tag = "ytm.host";
/** How long the player waits for PlaybackService to reach the foreground before it gives up. */
constexpr std::chrono::seconds GateTimeout{5};

std::int64_t MonotonicMs() {
    timespec Now{};
    clock_gettime(CLOCK_MONOTONIC, &Now);
    return static_cast<std::int64_t>(Now.tv_sec) * 1000 + Now.tv_nsec / 1'000'000;
}

} // namespace

struct EngineHost::State {
    mutable std::mutex Lock;
    std::int64_t CreatedAtMs = MonotonicMs();
    std::atomic<std::int32_t> MainEntries{0};
    std::atomic<std::int32_t> MainExits{0};
    std::string StartedBy;
    std::string FilesDir;
    bool bDirsSet = false;
    bool bFixtures = false;

    /** Serialises engine creation (it reads files and may take a moment; Lock stays free meanwhile). */
    std::mutex CreateLock;
    std::atomic<Engine*> TheEngine{nullptr};
    /** Owner; never reset, so TheEngine stays valid until the process ends. */
    std::unique_ptr<Engine> Owned;
    /** Told about the new engine (under CreateLock). */
    std::function<void(Engine&)> Ready;

    std::mutex GateLock;
    std::condition_variable GateCv;
    bool bForeground = false;
    std::function<void()> Requester;
};

EngineHost::EngineHost() : S(new State) {
    __android_log_print(ANDROID_LOG_INFO, Tag, "EngineHost created in pid %d", static_cast<int>(getpid()));
}

EngineHost& EngineHost::Get() {
    // Leaked on purpose: the host and its engine live until the process dies; static destructors
    // at exit would race the engine's and AAudio's threads.
    static EngineHost* Instance = new EngineHost();
    return *Instance;
}

void EngineHost::InitialiseDirs(const std::string& FilesDir, const std::string& NoBackupDir, const std::string& CacheDir) {
    std::lock_guard Guard(S->Lock);
    if (S->bDirsSet) return;
    if (const Result<void> Done = Paths::InitialiseRoots(FilesDir, NoBackupDir, CacheDir); !Done) {
        __android_log_print(ANDROID_LOG_ERROR, Tag, "InitialiseRoots failed: %s", Done.error().ToString().c_str());
        return;
    }
    S->FilesDir = FilesDir;
    S->bDirsSet = true;
    S->bFixtures = fixtures::IsEnabled(FilesDir);
    // The rotating log the diagnostic bundle reads (ADR-0322); logcat keeps getting Warning+ via LogSink.
    if (!Logger::GetLogger().EnableFileOutput(Paths::GetLogsDir()))
        __android_log_print(ANDROID_LOG_WARN, Tag, "file log not enabled");
}

void EngineHost::Attach(const char* Who) {
    std::lock_guard Guard(S->Lock);
    if (S->StartedBy.empty() && Who) S->StartedBy = Who;
    __android_log_print(ANDROID_LOG_INFO, Tag, "attach from %s (first: %s)", Who ? Who : "?", S->StartedBy.c_str());
}

int EngineHost::NoteMainEntered() {
    const int Run = ++S->MainEntries;
    __android_log_print(ANDROID_LOG_INFO, Tag, "Qt main() entered: run %d in pid %d", Run, static_cast<int>(getpid()));
    return Run;
}

void EngineHost::NoteMainExited() {
    const int Exits = ++S->MainExits;
    __android_log_print(ANDROID_LOG_INFO, Tag, "Qt main() returned: exit %d in pid %d", Exits, static_cast<int>(getpid()));
}

Result<Engine*> EngineHost::AcquireEngine(const EngineOptions& Options) {
    if (Engine* Existing = S->TheEngine.load()) return Existing;
    std::lock_guard Create(S->CreateLock);
    if (Engine* Existing = S->TheEngine.load()) return Existing;
    bool bFixtures = false;
    {
        std::lock_guard Guard(S->Lock);
        if (!S->bDirsSet) {
            __android_log_print(ANDROID_LOG_ERROR, Tag, "engine: requested before InitialiseDirs");
            return MakeError(ErrorCode::InvalidState, "EngineHost: directories not set");
        }
        bFixtures = S->bFixtures;
    }
    std::shared_ptr<IAndroidHost> Platform = GetAndroidHost();
    if (!Platform) {
        __android_log_print(ANDROID_LOG_ERROR, Tag, "engine: requested before the AndroidHost was bound");
        return MakeError(ErrorCode::InvalidState, "EngineHost: no AndroidHost");
    }
    EngineOptions Final = Options;
    // ADR-0331: the AAudio stream opens only while the media service is in the foreground.
    Final.OutputGate = [this] { return WaitForForeground(GateTimeout); };
    // ADR-0355: downloads wait until a transfer job or the dataSync service runs (DownloadJni.cpp).
    Final.bDownloadsSuspended = true;
    if (bFixtures) {
        // ADR-0334: local tracks only, never the network (no canary, no fallback WebView either).
        Final.bRunCanary = false;
        Final.bAllowFallback = false;
        Final.DownloadOpener = fixtures::DownloadOpener(Platform); // empty unless download fixtures are on
        Platform = Final.DownloadOpener ? fixtures::WrapDeadProxy(std::move(Platform)) : fixtures::WrapOffline(std::move(Platform));
    }
    const std::int64_t Started = MonotonicMs();
    Result<std::unique_ptr<Engine>> Made = Engine::Create(Final, std::move(Platform));
    if (!Made) {
        __android_log_print(ANDROID_LOG_ERROR, Tag, "engine: create failed: %s", Made.error().ToString().c_str());
        return std::unexpected(Made.error());
    }
    S->Owned = std::move(*Made);
    S->TheEngine.store(S->Owned.get());
    __android_log_print(ANDROID_LOG_INFO, Tag, "engine: created in %lld ms%s", static_cast<long long>(MonotonicMs() - Started),
                        !bFixtures ? "" : Final.DownloadOpener ? " (fixture mode: downloads)" : " (fixture mode: offline)");
    if (S->Ready) S->Ready(*S->Owned);
    return S->Owned.get();
}

Engine* EngineHost::EnsureEngine() {
    if (Engine* Existing = S->TheEngine.load()) return Existing;
    // Nothing in the process made it yet (a media button, the system's resumption or a download job
    // started it before any UI): the defaults, with the network policy of the last run. The UI's
    // settings-based options then find this one.
    EngineOptions Options;
    if (const std::optional<NetworkPolicySettings> Policy = NetworkPolicyFile::Load()) {
        Options.Quality = Policy->UnmeteredQuality;
        Options.MeteredQuality = Policy->MeteredQuality;
        Options.bMeteredPrefetch = Policy->bMeteredPrefetch;
        Options.bDownloadsUnmeteredOnly = Policy->bDownloadsUnmeteredOnly;
        Options.DownloadQuality = Policy->DownloadQuality;
    }
    const Result<Engine*> Made = AcquireEngine(Options);
    return Made ? *Made : nullptr;
}

Engine* EngineHost::GetEngine() const { return S->TheEngine.load(); }
bool EngineHost::EnableFixtures(const bool bDownloads) {
    if (!fixtures::Available()) return false;
    std::string FilesDir;
    {
        std::lock_guard Guard(S->Lock);
        if (!S->bDirsSet) return false;
        FilesDir = S->FilesDir;
    }
    std::lock_guard Create(S->CreateLock);
    if (S->TheEngine.load()) {
        std::lock_guard Guard(S->Lock);
        // Already on: nothing to do. Off with an engine running: it would need a new process.
        return S->bFixtures;
    }
    if (const Result<void> Seeded = fixtures::Seed(FilesDir, GetAndroidHost(), bDownloads); !Seeded) {
        __android_log_print(ANDROID_LOG_ERROR, Tag, "fixtures: %s", Seeded.error().ToString().c_str());
        return false;
    }
    std::lock_guard Guard(S->Lock);
    S->bFixtures = true;
    return true;
}

bool EngineHost::FixturesAvailable() const { return fixtures::Available(); }

bool EngineHost::PlayFixtures() {
    {
        std::lock_guard Guard(S->Lock);
        if (!S->bFixtures) return false;
    }
    Engine* E = EnsureEngine();
    if (!E) return false;
    // Repeat all: the three short tones loop for as long as a test needs playback (14.3.6).
    E->Queue().SetRepeat(RepeatMode::All);
    E->PlayTracks(fixtures::Tracks(), 0, QueueContext{});
    return true;
}

bool EngineHost::QueueFixtureDownloads() {
    {
        std::lock_guard Guard(S->Lock);
        if (!S->bFixtures) return false;
    }
    Engine* E = EnsureEngine();
    if (!E) return false;
    std::vector<DownloadTrack> Wanted;
    for (const Track& T : fixtures::DownloadTracks()) {
        Wanted.push_back({.VideoId = T.VideoId, .Title = T.Title, .Artists = T.Artists.front().Name, .Thumbnail = {}});
    }
    E->QueueDownloads(Wanted);
    return true;
}

void EngineHost::SetFixtureWifiOnly(const bool bWifiOnly) {
    Engine* E = S->TheEngine.load();
    if (!E || !Status().bFixtures) return;
    NetworkPolicySettings Policy = E->GetNetworkPolicySettings();
    Policy.bDownloadsUnmeteredOnly = bWifiOnly;
    E->SetNetworkPolicy(Policy);
}

void EngineHost::SetEngineReady(std::function<void(Engine&)> Ready) {
    std::lock_guard Create(S->CreateLock);
    S->Ready = std::move(Ready);
}

void EngineHost::SetForeground(const bool bForeground) {
    bool bChanged = false;
    {
        std::lock_guard Guard(S->GateLock);
        bChanged = S->bForeground != bForeground;
        S->bForeground = bForeground;
    }
    S->GateCv.notify_all();
    if (bChanged) __android_log_print(ANDROID_LOG_INFO, Tag, "output gate %s", bForeground ? "open (service in the foreground)" : "closed");
}

void EngineHost::SetForegroundRequester(std::function<void()> Requester) {
    std::lock_guard Guard(S->GateLock);
    S->Requester = std::move(Requester);
}

bool EngineHost::WaitForForeground(const std::chrono::milliseconds Timeout) {
    std::unique_lock Guard(S->GateLock);
    if (S->bForeground) return true;
    std::function<void()> Requester = S->Requester;
    Guard.unlock();
    __android_log_print(ANDROID_LOG_INFO, Tag, "output gate: waiting for the media service to reach the foreground");
    if (Requester) Requester();
    Guard.lock();
    const bool bOpen = S->GateCv.wait_for(Guard, Timeout, [this] { return S->bForeground; });
    if (!bOpen) __android_log_print(ANDROID_LOG_WARN, Tag, "output gate: no foreground service after %lld ms", static_cast<long long>(Timeout.count()));
    return bOpen;
}

HostStatus EngineHost::Status() const {
    HostStatus Out;
    Out.Pid = static_cast<std::int32_t>(getpid());
    {
        std::lock_guard Guard(S->Lock);
        Out.CreatedAtMs = S->CreatedAtMs;
        Out.StartedBy = S->StartedBy;
        Out.bFixtures = S->bFixtures;
    }
    Out.MainEntries = S->MainEntries.load();
    Out.MainExits = S->MainExits.load();
    {
        std::lock_guard Guard(S->GateLock);
        Out.bForeground = S->bForeground;
    }
    if (Engine* E = S->TheEngine.load()) {
        Out.bEngine = true;
        const PlayerState State = E->Playback().GetSnapshot().State;
        Out.bPlaying = State == PlayerState::Playing || State == PlayerState::Loading || State == PlayerState::Buffering;
    }
    return Out;
}

std::string EngineHost::StatusLine() const {
    const HostStatus St = Status();
    char Buffer[320];
    std::snprintf(Buffer, sizeof(Buffer), "pid=%d hostAgeMs=%lld mainEntries=%d mainExits=%d engine=%s playing=%s foreground=%s fixtures=%s startedBy=%s",
                  St.Pid, static_cast<long long>(MonotonicMs() - St.CreatedAtMs), St.MainEntries, St.MainExits, St.bEngine ? "on" : "off",
                  St.bPlaying ? "on" : "off", St.bForeground ? "on" : "off", St.bFixtures ? "on" : "off", St.StartedBy.empty() ? "-" : St.StartedBy.c_str());
    return Buffer;
}

} // namespace unsignedhx::android
