// Native half of the WebView self-tests (ROADMAP 14.4, ADR-0348), run on an emulator by the
// debug-only instrumentations com.unsignedhub.unrecorded.selftest.WebSelfTest
// (tools/android/login-selftest.ps1) and .LoginSpike (tools/android/login-spike.ps1, a human signs
// in; never run by tests). Like HostSelfTest.cpp, the natives are bound only when the test class is
// in the APK (debug builds).
//
// The engine side is the real one: RunInteractiveLogin -> PlatformLogin -> LoginActivity, the
// session through CredentialStore (Keystore-sealed, in a scratch file under its own key), and the
// fallback player through FallbackBackend -> FallbackViewHost -> FallbackPlayer.
// Cookie values never leave this file: the reports carry counts, names (spike) and yes/no checks.

#include <android/log.h>
#include <jni.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "app/android/native/AndroidHost.h"
#include "engine/Public/Audio/Player.h"
#include "engine/Public/Auth/CredentialStore.h"
#include "engine/Public/Auth/LoginWindow.h"
#include "engine/Public/Auth/PlatformLogin.h"
#include "engine/Public/Crypto/KeystoreEnvelope.h"
#include "engine/Public/Crypto/SecureMemory.h"
#include "engine/Public/Playback/FallbackBackend.h"
#include "engine/Public/Playback/FallbackView.h"

namespace unsignedhx::android {

namespace {

constexpr const char* Tag = "ytm.webtest";
constexpr const char* TestClass = "com/unsignedhub/unrecorded/selftest/WebSelfTest";
constexpr const char* SpikeClass = "com/unsignedhub/unrecorded/selftest/LoginSpike";
constexpr const char* TestKey = "unrecorded.selftest.login.v1";
/** The fake page's SAPISID (debug/assets/selftest/ytm-home.html). Not a real cookie. */
constexpr const char* FakeSapisid = "selftest-fake-sapisid-0000";

std::string ToUtf8(JNIEnv* Env, jstring Text) {
    if (!Text) return {};
    const char* Chars = Env->GetStringUTFChars(Text, nullptr);
    std::string Out = Chars ? Chars : "";
    if (Chars) Env->ReleaseStringUTFChars(Text, Chars);
    return Out;
}

jstring Utf(JNIEnv* Env, const std::string& Text) { return Env->NewStringUTF(Text.c_str()); }

struct LoginRun {
    std::stop_source Stop;
    std::future<Result<CookieJar>> Done;
    std::jthread Thread;
};

std::mutex RunMutex;
std::unique_ptr<LoginRun> Running;

void NativeStartLogin(JNIEnv*, jclass, jboolean bAddAccount, jboolean bCookiesFile) {
    std::scoped_lock Lock(RunMutex);
    if (bCookiesFile == JNI_TRUE) PlatformLogin::Get().RequestCookiesFileNext();
    auto Run = std::make_unique<LoginRun>();
    std::promise<Result<CookieJar>> Promise;
    Run->Done = Promise.get_future();
    const std::stop_token Token = Run->Stop.get_token();
    const bool bAdd = bAddAccount == JNI_TRUE;
    Run->Thread = std::jthread([P = std::move(Promise), Token, bAdd]() mutable {
        LoginOptions Options;
        Options.StopToken = Token;
        Options.bAddAccount = bAdd;
        P.set_value(RunInteractiveLogin(Options)); // the engine's own entry point
    });
    Running = std::move(Run);
}

void NativeStopLogin(JNIEnv*, jclass) {
    std::scoped_lock Lock(RunMutex);
    if (Running) Running->Stop.request_stop();
}

/**
 * Waits for the running sign-in. On success the session goes through CredentialStore in a scratch
 * file (Keystore-sealed under the test's own key), is read back and compared, then deleted.
 * Returns "ok cookies=N fake=1 stored=1" or "error <code text>" or "pending".
 */
jstring NativeAwaitLogin(JNIEnv* Env, jclass, jlong TimeoutMs, jstring ScratchDir) {
    std::unique_ptr<LoginRun> Run;
    {
        std::scoped_lock Lock(RunMutex);
        if (!Running) return Utf(Env, "error no sign-in running");
        if (Running->Done.wait_for(std::chrono::milliseconds(TimeoutMs)) != std::future_status::ready) return Utf(Env, "pending");
        Run = std::move(Running);
    }
    Result<CookieJar> Jar = Run->Done.get();
    if (!Jar) return Utf(Env, "error " + Jar.error().ToString());
    const bool bFake = Jar->Get("SAPISID") == std::optional<std::string>(FakeSapisid);
    KeystoreEnvelope::SetProcessHost(GetAndroidHost());
    const std::filesystem::path File = std::filesystem::path(ToUtf8(Env, ScratchDir)) / "selftest-cookies.bin";
    const CredentialStore Store(File, SecretProtectorOptions{.KeyName = TestKey});
    const Result<void> Saved = Store.Save(*Jar);
    const Result<CookieJar> Loaded = Saved ? Store.Load() : Result<CookieJar>(std::unexpected(Saved.error()));
    const bool bMatch = Loaded && Loaded->ToHeader() == Jar->ToHeader();
    (void)Store.Clear();
    if (const auto Host = GetAndroidHost()) (void)Host->DeleteKey(TestKey);
    return Utf(Env, std::format("ok cookies={} fake={} stored={}{}", Jar->Size(), bFake ? 1 : 0, bMatch ? 1 : 0,
                                Saved ? "" : " (" + Saved.error().ToString() + ")"));
}

jstring NativeWipe(JNIEnv* Env, jclass) {
    const Result<void> R = DeleteLoginProfile({});
    return Utf(Env, R ? "ok" : "error " + R.error().ToString());
}

// --- Fallback ---

std::mutex FallbackMutex;
std::unique_ptr<FallbackBackend> Fallback;

jstring NativeFallback(JNIEnv* Env, jclass, jstring Command, jlong Arg) {
    const std::string Cmd = ToUtf8(Env, Command);
    std::scoped_lock Lock(FallbackMutex);
    if (Cmd == "start") {
        Fallback = std::make_unique<FallbackBackend>(FallbackOptions{});
        const Result<void> R = Fallback->Start();
        return Utf(Env, R ? "ok" : "error " + R.error().ToString());
    }
    if (Cmd == "destroy") {
        Fallback.reset();
        return Utf(Env, "ok");
    }
    if (!Fallback) return Utf(Env, "error not started");
    if (Cmd.starts_with("load:")) {
        const Result<void> R = Fallback->Load(Cmd.substr(5));
        return Utf(Env, R ? "ok" : "error " + R.error().ToString());
    }
    if (Cmd == "play") Fallback->Play();
    else if (Cmd == "pause") Fallback->Pause();
    else if (Cmd == "seek") Fallback->Seek(std::chrono::milliseconds(Arg));
    else if (Cmd == "volume") Fallback->SetVolume(static_cast<float>(Arg) / 100.0f);
    else if (Cmd == "stop") Fallback->Stop();
    else if (Cmd != "state") return Utf(Env, "error unknown command");
    const auto Stats = FallbackViewHost::Get().GetStats();
    return Utf(Env, std::format("state={} pos={} dur={} ad={} accepted={} badSource={} badShape={}", PlayerStateName(Fallback->GetState()),
                                Fallback->GetPosition().count(), Fallback->GetDuration().count(), Fallback->IsPlayingAd() ? 1 : 0, Stats.Accepted,
                                Stats.RejectedSource, Stats.RejectedShape));
}

/** Feeds one message to the host as if a frame sent it (origin and frame checks). */
jboolean NativeInjectMessage(JNIEnv* Env, jclass, jstring Origin, jboolean bMainFrame, jstring Json) {
    return FallbackViewHost::Get().OnPageMessage(ToUtf8(Env, Origin), bMainFrame == JNI_TRUE, ToUtf8(Env, Json)) ? JNI_TRUE : JNI_FALSE;
}

// --- The 14.4.0 spike: a human signs in; only cookie names are reported, the session is dropped ---

jstring NativeSpikeLogin(JNIEnv* Env, jclass, jlong TimeoutMs) {
    LoginOptions Options;
    std::stop_source Stop;
    Options.StopToken = Stop.get_token();
    auto Future = std::async(std::launch::async, [&Options] { return RunInteractiveLogin(Options); });
    if (Future.wait_for(std::chrono::milliseconds(TimeoutMs)) != std::future_status::ready) {
        Stop.request_stop();
        PlatformLogin::Get().Cancel();
    }
    Result<CookieJar> Jar = Future.get();
    if (!Jar) return Utf(Env, "error " + Jar.error().ToString());
    std::string Header = Jar->ToHeader();
    std::vector<std::string> Names;
    std::string_view Rest = Header;
    while (!Rest.empty()) {
        const std::size_t End = Rest.find("; ");
        const std::string_view Pair = Rest.substr(0, End);
        Names.emplace_back(Pair.substr(0, Pair.find('=')));
        Rest = End == std::string_view::npos ? std::string_view{} : Rest.substr(End + 2);
    }
    SecureMemory::Zero(Header.data(), Header.size());
    std::ranges::sort(Names);
    std::string Line = std::format("ok signedIn={} cookies={} names=", Jar->HasSignedInSession() ? 1 : 0, Jar->Size());
    for (std::size_t I = 0; I < Names.size(); ++I) Line += (I ? "," : "") + Names[I];
    return Utf(Env, Line); // the jar is dropped here: the spike never stores a session
}

void Bind(JNIEnv* Env, const char* ClassName, const JNINativeMethod* Methods, jint Count) {
    jclass Class = Env->FindClass(ClassName);
    if (!Class) {
        Env->ExceptionClear(); // release builds: no test class, nothing to bind
        return;
    }
    if (Env->RegisterNatives(Class, Methods, Count) != JNI_OK) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "RegisterNatives failed for %s", ClassName);
    }
    Env->DeleteLocalRef(Class);
}

} // namespace

void RegisterWebSelfTestNatives(JNIEnv* Env) {
    const JNINativeMethod TestMethods[] = {
        {"nativeStartLogin", "(ZZ)V", reinterpret_cast<void*>(&NativeStartLogin)},
        {"nativeStopLogin", "()V", reinterpret_cast<void*>(&NativeStopLogin)},
        {"nativeAwaitLogin", "(JLjava/lang/String;)Ljava/lang/String;", reinterpret_cast<void*>(&NativeAwaitLogin)},
        {"nativeWipe", "()Ljava/lang/String;", reinterpret_cast<void*>(&NativeWipe)},
        {"nativeFallback", "(Ljava/lang/String;J)Ljava/lang/String;", reinterpret_cast<void*>(&NativeFallback)},
        {"nativeInjectMessage", "(Ljava/lang/String;ZLjava/lang/String;)Z", reinterpret_cast<void*>(&NativeInjectMessage)},
    };
    Bind(Env, TestClass, TestMethods, static_cast<jint>(std::size(TestMethods)));
    const JNINativeMethod SpikeMethods[] = {
        {"nativeSpikeLogin", "(J)Ljava/lang/String;", reinterpret_cast<void*>(&NativeSpikeLogin)},
    };
    Bind(Env, SpikeClass, SpikeMethods, static_cast<jint>(std::size(SpikeMethods)));
}

} // namespace unsignedhx::android
