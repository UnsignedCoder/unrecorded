// JNI for the media session (ROADMAP 14.3, ADR-0330): the natives of
// com.unsignedhub.unrecorded.EngineSession, which PlaybackService and EnginePlayer use. Kotlin
// reads the engine's state as one JSON snapshot (PlaybackSessionState plus the like state) and is
// told to read it again through EngineSession.onNativeChanged(), called from an engine thread
// whenever something the session shows changed (not on every 1 Hz position tick).

#include <android/log.h>
#include <jni.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <future>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "app/android/native/AndroidHost.h"
#include "app/android/native/EngineHost.h"
#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Api/Events.h"
#include "engine/Public/Jam/JamClient.h"
#include "engine/Public/Playback/PlaybackSessionState.h"

namespace unsignedhx::android {
namespace {

constexpr const char* Tag = "ytm.session";
constexpr const char* SessionClassName = "com/unsignedhub/unrecorded/EngineSession";
/** Artwork larger than this is refused (the cache already caps a download at 8 MB). */
constexpr std::size_t MaxArtworkBytes = 4 * 1024 * 1024;
/** How long a Media3 bitmap load waits for the thumbnail cache. */
constexpr std::chrono::seconds ArtworkTimeout{15};
/** A position this far from where the session extrapolates it is a seek the session must hear about. */
constexpr std::int64_t PositionJumpMs = 1500;

jclass SessionClass = nullptr; // global reference
jmethodID OnChangedId = nullptr;
jmethodID OnForegroundWantedId = nullptr;

struct SessionState {
    std::mutex Lock;
    bool bStarted = false;
    EventSubscription PlaybackSub;
    EventSubscription QueueSub;
    /** What the user just set, by video id (the queue's own Track::Like is what YouTube said). */
    std::unordered_map<std::string, bool> LikeOverrides;
    /** Change detection for onNativeChanged. */
    std::string LastKey;
    std::int64_t LastPositionMs = 0;
    std::chrono::steady_clock::time_point LastAt;
    bool bLastPlaying = false;
};

SessionState& State() {
    static SessionState* Instance = new SessionState(); // leaked: engine threads may call in at exit
    return *Instance;
}

bool IsLiked(const PlaybackSnapshot& Snap) {
    if (!Snap.Current) return false;
    SessionState& S = State();
    std::lock_guard Guard(S.Lock);
    if (const auto It = S.LikeOverrides.find(Snap.Current->Song.VideoId); It != S.LikeOverrides.end()) return It->second;
    return Snap.Current->Song.Like == LikeStatus::Like;
}

PlaybackSessionState Describe(Engine& E) {
    PlaybackSnapshot Snap = E.Playback().GetSnapshot();
    // The snapshot's position is the one last published (a seek publishes before the decoder has
    // moved, and playing publishes only now and then); the live clock is what a controller should see.
    if (Snap.Current) Snap.Position = E.Playback().GetLivePosition();
    const bool bHasNext = E.Queue().PeekNext().has_value();
    return PlaybackSessionState::FromSnapshot(Snap, bHasNext, IsLiked(Snap));
}

void CallStatic(jmethodID Method) {
    if (!SessionClass || !Method) return;
    JNIEnv* Env = AttachedThreadEnv();
    if (!Env) return;
    Env->CallStaticVoidMethod(SessionClass, Method);
    if (Env->ExceptionCheck()) {
        Env->ExceptionDescribe();
        Env->ExceptionClear();
    }
}

/** Calls onNativeChanged when the session would show something new. Runs on engine threads. */
void MaybeNotify(bool bForce) {
    Engine* E = EngineHost::Get().GetEngine();
    if (!E) return;
    const PlaybackSessionState St = Describe(*E);
    const std::string Key = std::to_string(static_cast<int>(St.PlaybackStatus)) + '|' + std::to_string(static_cast<int>(St.Raw)) + '|' +
                            std::to_string(St.ItemId) + '|' + St.VideoId + '|' + std::to_string(St.DurationMs) + '|' + (St.bLiked ? "L" : "-") +
                            (St.bHasNext ? "N" : "-") + '|' + St.Title + '|' + St.ArtworkUrl + '|' + St.Error;
    const auto Now = std::chrono::steady_clock::now();
    bool bNotify = bForce;
    {
        SessionState& S = State();
        std::lock_guard Guard(S.Lock);
        if (Key != S.LastKey) {
            bNotify = true;
        } else {
            std::int64_t Expected = S.LastPositionMs;
            if (S.bLastPlaying) Expected += std::chrono::duration_cast<std::chrono::milliseconds>(Now - S.LastAt).count();
            if (std::llabs(St.PositionMs - Expected) > PositionJumpMs) bNotify = true;
        }
        S.LastKey = Key;
        S.LastPositionMs = St.PositionMs;
        S.LastAt = Now;
        S.bLastPlaying = St.IsPlaying();
    }
    if (bNotify) CallStatic(OnChangedId);
}

std::string ToUtf8(JNIEnv* Env, jstring Text) {
    if (!Text) return {};
    const char* Chars = Env->GetStringUTFChars(Text, nullptr);
    std::string Out = Chars ? Chars : "";
    if (Chars) Env->ReleaseStringUTFChars(Text, Chars);
    return Out;
}

Engine* Ready() { return EngineHost::Get().EnsureEngine(); }

bool InFixtureMode() { return EngineHost::Get().Status().bFixtures; }

// --- Natives ---

jboolean NativeStart(JNIEnv*, jclass) {
    Engine* E = Ready();
    if (!E) return JNI_FALSE;
    SessionState& S = State();
    {
        std::lock_guard Guard(S.Lock);
        if (S.bStarted) return JNI_TRUE;
        S.bStarted = true;
        S.PlaybackSub = E->Events().Subscribe<Events::PlaybackChanged>([](const Events::PlaybackChanged&) { MaybeNotify(false); });
        S.QueueSub = E->Events().Subscribe<Events::QueueChanged>([](const Events::QueueChanged&) { MaybeNotify(false); });
    }
    return JNI_TRUE;
}

jstring NativeSnapshot(JNIEnv* Env, jclass) {
    nlohmann::json Out = nlohmann::json::object();
    Engine* E = EngineHost::Get().GetEngine();
    Out["engine"] = E != nullptr;
    Out["fixtures"] = InFixtureMode();
    if (E) {
        const PlaybackSessionState St = Describe(*E);
        Out["status"] = static_cast<int>(St.PlaybackStatus);
        Out["raw"] = static_cast<int>(St.Raw);
        Out["title"] = St.Title;
        Out["artist"] = St.Artist;
        Out["album"] = St.Album;
        Out["artworkUrl"] = St.ArtworkUrl;
        Out["videoId"] = St.VideoId;
        Out["itemId"] = std::to_string(St.ItemId);
        Out["positionMs"] = St.PositionMs;
        Out["durationMs"] = St.DurationMs;
        Out["liked"] = St.bLiked;
        Out["hasNext"] = St.bHasNext;
        Out["error"] = St.Error;
        Out["playing"] = St.IsPlaying();
        Out["wantsPlayback"] = St.WantsPlayback();
        Out["canSeek"] = St.CanSeek();
        // Rating needs an account; fixture mode keeps likes local (no network at all, ADR-0334).
        Out["canLike"] = St.HasTrack() && (InFixtureMode() || E->IsSignedIn());
        Out["duckGain"] = E->Playback().GetDuckGain();
    }
    // nlohmann escapes everything; titles are untrusted data and only ever shown as text.
    const std::string Text = Out.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    return Env->NewStringUTF(Text.c_str());
}

void NativePlay(JNIEnv*, jclass) {
    Engine* E = Ready();
    if (!E) return;
    const PlaybackSnapshot Snap = E->Playback().GetSnapshot();
    if (!Snap.Current) return;
    switch (Snap.State) {
    case PlayerState::Paused:
        E->Playback().SetPaused(false); // also starts a cued song from its position (v16)
        break;
    case PlayerState::Idle:
    case PlayerState::Ended:
    case PlayerState::Error:
        E->Playback().PlayCurrent();
        break;
    default:
        break; // already playing or about to
    }
}

void NativePause(JNIEnv*, jclass) {
    if (Engine* E = EngineHost::Get().GetEngine()) E->Playback().SetPaused(true);
}

void NativeNext(JNIEnv*, jclass) {
    if (Engine* E = Ready()) E->Playback().Next();
}

void NativePrevious(JNIEnv*, jclass) {
    if (Engine* E = Ready()) E->Playback().Previous();
}

void NativeSeek(JNIEnv*, jclass, const jlong PositionMs) {
    if (Engine* E = Ready()) E->Playback().Seek(std::chrono::milliseconds{PositionMs < 0 ? 0 : PositionMs});
}

void NativeStop(JNIEnv*, jclass) {
    if (Engine* E = EngineHost::Get().GetEngine()) E->Playback().Stop();
}

jboolean NativeToggleLike(JNIEnv*, jclass) {
    Engine* E = Ready();
    if (!E) return JNI_FALSE;
    const PlaybackSnapshot Snap = E->Playback().GetSnapshot();
    if (!Snap.Current || Snap.Current->Song.VideoId.empty()) return JNI_FALSE;
    const std::string VideoId = Snap.Current->Song.VideoId;
    const bool bWas = IsLiked(Snap);
    const bool bNow = !bWas;
    const bool bLocalOnly = InFixtureMode();
    if (!bLocalOnly && !E->IsSignedIn()) return bWas ? JNI_TRUE : JNI_FALSE;
    {
        std::lock_guard Guard(State().Lock);
        State().LikeOverrides[VideoId] = bNow;
    }
    MaybeNotify(true);
    if (!bLocalOnly) {
        // Optimistic, like the desktop: the request is rate-limited and debounced by the engine.
        E->RateTrack(VideoId, bNow ? LikeStatus::Like : LikeStatus::Indifferent, [VideoId, bWas](Result<void> Done) {
            if (Done) return;
            __android_log_print(ANDROID_LOG_WARN, Tag, "rating failed: %s", Done.error().ToString().c_str());
            {
                std::lock_guard Guard(State().Lock);
                State().LikeOverrides[VideoId] = bWas;
            }
            MaybeNotify(true);
        });
    }
    return bNow ? JNI_TRUE : JNI_FALSE;
}

void NativeSetDuckGain(JNIEnv*, jclass, const jfloat Gain) {
    if (Engine* E = EngineHost::Get().GetEngine()) E->Playback().SetDuckGain(Gain);
}

jbyteArray NativeThumbnail(JNIEnv* Env, jclass, jstring Url, const jint SizePx) {
    Engine* E = EngineHost::Get().GetEngine();
    if (!E) return nullptr;
    const std::string Text = ToUtf8(Env, Url);
    if (Text.empty()) return nullptr;
    auto Promise = std::make_shared<std::promise<Result<std::string>>>();
    std::future<Result<std::string>> Future = Promise->get_future();
    E->GetThumbnail(Text, SizePx, [Promise](Result<std::string> Bytes) { Promise->set_value(std::move(Bytes)); });
    if (Future.wait_for(ArtworkTimeout) != std::future_status::ready) return nullptr;
    Result<std::string> Bytes = Future.get();
    if (!Bytes || Bytes->empty() || Bytes->size() > MaxArtworkBytes) return nullptr;
    jbyteArray Out = Env->NewByteArray(static_cast<jsize>(Bytes->size()));
    if (!Out) return nullptr;
    Env->SetByteArrayRegion(Out, 0, static_cast<jsize>(Bytes->size()), reinterpret_cast<const jbyte*>(Bytes->data()));
    return Out;
}

void NativeSetForeground(JNIEnv*, jclass, const jboolean bForeground) { EngineHost::Get().SetForeground(bForeground == JNI_TRUE); }

jboolean NativeFixturesAvailable(JNIEnv*, jclass) {
    return EngineHost::Get().FixturesAvailable() ? JNI_TRUE : JNI_FALSE;
}

jboolean NativeEnableFixtures(JNIEnv*, jclass) { return EngineHost::Get().EnableFixtures() ? JNI_TRUE : JNI_FALSE; }

jboolean NativePlayFixtures(JNIEnv*, jclass) { return EngineHost::Get().PlayFixtures() ? JNI_TRUE : JNI_FALSE; }

// --- Jam on the emulator (ROADMAP 14.3.6, ADR-0336; debug fixture mode only) ---

const char* JamConnectionName(const JamConnectionState S) {
    switch (S) {
        case JamConnectionState::Idle: return "idle";
        case JamConnectionState::Connecting: return "connecting";
        case JamConnectionState::Connected: return "connected";
        case JamConnectionState::Reconnecting: return "reconnecting";
        case JamConnectionState::Ended: return "ended";
    }
    return "?";
}

const char* JamSyncName(const JamSyncState S) {
    switch (S) {
        case JamSyncState::Idle: return "idle";
        case JamSyncState::Loading: return "loading";
        case JamSyncState::Waiting: return "waiting";
        case JamSyncState::InSync: return "in-sync";
        case JamSyncState::Correcting: return "correcting";
        case JamSyncState::Seeking: return "seeking";
        case JamSyncState::Unavailable: return "unavailable";
        case JamSyncState::OpenLoop: return "open-loop";
        case JamSyncState::Resyncing: return "resyncing";
    }
    return "?";
}

/** Only a server on this device's loopback (adb reverse to a test server on the PC). */
bool IsLoopbackServer(const std::string& Url) {
    for (const char* Prefix : {"ws://127.0.0.1:", "http://127.0.0.1:"}) {
        if (Url.rfind(Prefix, 0) == 0) return true;
    }
    return false;
}

/** Logs the guest's sync once every 10 s while in a Jam (tag ytm.jam), the 14.3.6 record. */
void JamStatusLoop() {
    const auto Start = std::chrono::steady_clock::now();
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds{10});
        Engine* E = EngineHost::Get().GetEngine();
        if (!E) continue;
        const JamClientSnapshot J = E->Jam().GetSnapshot();
        const PlaybackSnapshot P = E->Playback().GetSnapshot();
        const double Elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - Start).count();
        __android_log_print(ANDROID_LOG_INFO, "ytm.jam", "status t=%.0f conn=%s role=%s people=%zu item=%s pos=%lld playing=%s sync=%s drift=%.0f rate=%.4f rtt=%.1f%s",
                            Elapsed, JamConnectionName(J.Connection), J.bIsHost ? "host" : "guest", J.Room.Participants.size(),
                            P.Current ? P.Current->Song.VideoId.c_str() : "-", static_cast<long long>(E->Playback().GetLivePosition().count()),
                            P.State == PlayerState::Playing ? "yes" : "no", JamSyncName(J.Sync.State), J.Sync.DriftMs, J.Sync.Rate, J.ClockRttMs,
                            J.bResyncing ? " resyncing" : "");
        if (J.Connection == JamConnectionState::Ended) {
            __android_log_print(ANDROID_LOG_INFO, "ytm.jam", "ended: %s", J.EndReason.c_str());
            return;
        }
    }
}

jboolean NativeJamJoin(JNIEnv* Env, jclass, jstring Server, jstring Token) {
    const std::string Url = ToUtf8(Env, Server);
    const std::string Link = ToUtf8(Env, Token);
    if (!InFixtureMode() || !IsLoopbackServer(Url) || Link.empty() || Link.size() > 512) {
        __android_log_print(ANDROID_LOG_WARN, "ytm.jam", "join refused (fixture mode and a loopback server only)");
        return JNI_FALSE;
    }
    Engine* E = Ready();
    if (!E) return JNI_FALSE;
    E->Jam().Join(Url, Link);
    static std::once_flag Logger;
    std::call_once(Logger, [] { std::thread(JamStatusLoop).detach(); });
    __android_log_print(ANDROID_LOG_INFO, "ytm.jam", "joining %s", Url.c_str()); // the server, never the token
    return JNI_TRUE;
}

void NativeJamLeave(JNIEnv*, jclass) {
    if (Engine* E = EngineHost::Get().GetEngine()) E->Jam().Leave();
}

const JNINativeMethod SessionMethods[] = {
    {"nativeStart", "()Z", reinterpret_cast<void*>(&NativeStart)},
    {"nativeSnapshot", "()Ljava/lang/String;", reinterpret_cast<void*>(&NativeSnapshot)},
    {"nativePlay", "()V", reinterpret_cast<void*>(&NativePlay)},
    {"nativePause", "()V", reinterpret_cast<void*>(&NativePause)},
    {"nativeNext", "()V", reinterpret_cast<void*>(&NativeNext)},
    {"nativePrevious", "()V", reinterpret_cast<void*>(&NativePrevious)},
    {"nativeSeek", "(J)V", reinterpret_cast<void*>(&NativeSeek)},
    {"nativeStop", "()V", reinterpret_cast<void*>(&NativeStop)},
    {"nativeToggleLike", "()Z", reinterpret_cast<void*>(&NativeToggleLike)},
    {"nativeSetDuckGain", "(F)V", reinterpret_cast<void*>(&NativeSetDuckGain)},
    {"nativeThumbnail", "(Ljava/lang/String;I)[B", reinterpret_cast<void*>(&NativeThumbnail)},
    {"nativeSetForeground", "(Z)V", reinterpret_cast<void*>(&NativeSetForeground)},
    {"nativeFixturesAvailable", "()Z", reinterpret_cast<void*>(&NativeFixturesAvailable)},
    {"nativeEnableFixtures", "()Z", reinterpret_cast<void*>(&NativeEnableFixtures)},
    {"nativePlayFixtures", "()Z", reinterpret_cast<void*>(&NativePlayFixtures)},
    {"nativeJamJoin", "(Ljava/lang/String;Ljava/lang/String;)Z", reinterpret_cast<void*>(&NativeJamJoin)},
    {"nativeJamLeave", "()V", reinterpret_cast<void*>(&NativeJamLeave)},
};

} // namespace

bool RegisterPlaybackNatives(JNIEnv* Env) {
    jclass Local = Env->FindClass(SessionClassName);
    if (!Local) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "class %s not found", SessionClassName);
        return false;
    }
    SessionClass = static_cast<jclass>(Env->NewGlobalRef(Local));
    Env->DeleteLocalRef(Local);
    OnChangedId = Env->GetStaticMethodID(SessionClass, "onNativeChanged", "()V");
    OnForegroundWantedId = Env->GetStaticMethodID(SessionClass, "onForegroundWanted", "()V");
    if (!OnChangedId || !OnForegroundWantedId) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "EngineSession up-calls not found");
        return false;
    }
    if (Env->RegisterNatives(SessionClass, SessionMethods, static_cast<jint>(std::size(SessionMethods))) != JNI_OK) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "RegisterNatives failed for EngineSession");
        return false;
    }
    // ADR-0331, ADR-0365: a play that waits for the foreground asks for the media service, running
    // or not: a song started from the UI, a Jam or another Connect device may come before any service.
    EngineHost::Get().SetForegroundRequester([] { CallStatic(OnForegroundWantedId); });
    return true;
}

} // namespace unsignedhx::android
