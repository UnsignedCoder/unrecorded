// EngineHost (ADR-0253, ADR-0286): see EngineHost.h.

#include "app/android/native/EngineHost.h"

#include <aaudio/AAudio.h>
#include <android/log.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <numbers>

#include "app/android/native/AndroidHost.h"
#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Core/Logger.h"
#include "engine/Public/Core/Paths.h"

namespace unsignedhx::android {
namespace {

constexpr const char* Tag = "ytm.host";

std::int64_t MonotonicMs() {
    timespec Now{};
    clock_gettime(CLOCK_MONOTONIC, &Now);
    return static_cast<std::int64_t>(Now.tv_sec) * 1000 + Now.tv_nsec / 1'000'000;
}

/** The spike's audio: 440 Hz at -24 dBFS, float stereo, generated on AAudio's callback thread. */
struct Tone {
    AAudioStream* Stream = nullptr;
    double Phase = 0.0;
    std::int32_t SampleRate = 48000;

    static aaudio_data_callback_result_t OnData(AAudioStream*, void* User, void* Audio, std::int32_t Frames) {
        auto* Self = static_cast<Tone*>(User);
        auto* Out = static_cast<float*>(Audio);
        const double Step = 2.0 * std::numbers::pi * 440.0 / Self->SampleRate;
        for (std::int32_t I = 0; I < Frames; ++I) {
            const float Sample = static_cast<float>(0.063 * std::sin(Self->Phase));
            Out[2 * I] = Sample;
            Out[2 * I + 1] = Sample;
            Self->Phase += Step;
            if (Self->Phase > 2.0 * std::numbers::pi) Self->Phase -= 2.0 * std::numbers::pi;
        }
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }

    bool Start() {
        if (Stream) return true;
        AAudioStreamBuilder* Builder = nullptr;
        if (AAudio_createStreamBuilder(&Builder) != AAUDIO_OK) return false;
        AAudioStreamBuilder_setFormat(Builder, AAUDIO_FORMAT_PCM_FLOAT);
        AAudioStreamBuilder_setChannelCount(Builder, 2);
        AAudioStreamBuilder_setUsage(Builder, AAUDIO_USAGE_MEDIA);
        AAudioStreamBuilder_setContentType(Builder, AAUDIO_CONTENT_TYPE_MUSIC);
        AAudioStreamBuilder_setPerformanceMode(Builder, AAUDIO_PERFORMANCE_MODE_POWER_SAVING);
        AAudioStreamBuilder_setDataCallback(Builder, &Tone::OnData, this);
        const aaudio_result_t Opened = AAudioStreamBuilder_openStream(Builder, &Stream);
        AAudioStreamBuilder_delete(Builder);
        if (Opened != AAUDIO_OK) {
            __android_log_print(ANDROID_LOG_ERROR, Tag, "tone: openStream failed: %s", AAudio_convertResultToText(Opened));
            Stream = nullptr;
            return false;
        }
        SampleRate = AAudioStream_getSampleRate(Stream);
        const aaudio_result_t Started = AAudioStream_requestStart(Stream);
        if (Started != AAUDIO_OK) {
            __android_log_print(ANDROID_LOG_ERROR, Tag, "tone: requestStart failed: %s", AAudio_convertResultToText(Started));
            AAudioStream_close(Stream);
            Stream = nullptr;
            return false;
        }
        __android_log_print(ANDROID_LOG_INFO, Tag, "tone: playing at %d Hz", SampleRate);
        return true;
    }

    void Stop() {
        if (!Stream) return;
        AAudioStream_requestStop(Stream);
        AAudioStream_close(Stream);
        Stream = nullptr;
        __android_log_print(ANDROID_LOG_INFO, Tag, "tone: stopped");
    }
};

} // namespace

struct EngineHost::State {
    mutable std::mutex Lock;
    std::int64_t CreatedAtMs = MonotonicMs();
    std::atomic<std::int32_t> MainEntries{0};
    std::atomic<std::int32_t> MainExits{0};
    std::string StartedBy;
    bool bDirsSet = false;
    Tone TheTone;
    std::mutex EngineLock; ///< held while the engine is created (seconds), apart from Lock
    std::atomic<Engine*> TheEngine{nullptr}; ///< leaked with the host (see Get)
};

EngineHost::EngineHost() : S(new State) {
    __android_log_print(ANDROID_LOG_INFO, Tag, "EngineHost created in pid %d", static_cast<int>(getpid()));
}

EngineHost& EngineHost::Get() {
    // Leaked on purpose: the host lives until the process dies, and a static destructor would
    // race the AAudio callback thread at exit.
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
    S->bDirsSet = true;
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

bool EngineHost::StartTone() {
    std::lock_guard Guard(S->Lock);
    return S->TheTone.Start();
}

void EngineHost::StopTone() {
    std::lock_guard Guard(S->Lock);
    S->TheTone.Stop();
}

Result<Engine*> EngineHost::AcquireEngine(const EngineOptions& Options) {
    std::lock_guard Guard(S->EngineLock);
    if (Engine* Existing = S->TheEngine.load()) {
        return Existing;
    }
    const std::int64_t Start = MonotonicMs();
    Result<std::unique_ptr<Engine>> Created = Engine::Create(Options, GetAndroidHost());
    if (!Created) {
        __android_log_print(ANDROID_LOG_ERROR, Tag, "engine: create failed: %s", Created.error().ToString().c_str());
        return std::unexpected(Created.error());
    }
    S->TheEngine.store(Created->release());
    __android_log_print(ANDROID_LOG_INFO, Tag, "engine: created in %lld ms", static_cast<long long>(MonotonicMs() - Start));
    return S->TheEngine.load();
}

Engine* EngineHost::GetEngine() const { return S->TheEngine.load(); }

HostStatus EngineHost::Status() const {
    std::lock_guard Guard(S->Lock);
    HostStatus Out;
    Out.Pid = static_cast<std::int32_t>(getpid());
    Out.CreatedAtMs = S->CreatedAtMs;
    Out.MainEntries = S->MainEntries.load();
    Out.MainExits = S->MainExits.load();
    Out.bToneRunning = S->TheTone.Stream != nullptr;
    Out.StartedBy = S->StartedBy;
    return Out;
}

std::string EngineHost::StatusLine() const {
    const HostStatus St = Status();
    char Buffer[256];
    std::snprintf(Buffer, sizeof(Buffer), "pid=%d hostAgeMs=%lld mainEntries=%d mainExits=%d tone=%s startedBy=%s", St.Pid,
                  static_cast<long long>(MonotonicMs() - St.CreatedAtMs), St.MainEntries, St.MainExits, St.bToneRunning ? "on" : "off",
                  St.StartedBy.empty() ? "-" : St.StartedBy.c_str());
    return Buffer;
}

} // namespace unsignedhx::android
