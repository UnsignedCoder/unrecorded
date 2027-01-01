// JNI for the download host (ROADMAP 14.7.2, ADR-0355): the natives of
// com.unsignedhub.unrecorded.DownloadHost. On Android downloads run only while the system allows
// it: inside a user-initiated data transfer job (API 34+) or the dataSync foreground service
// (API 30-33). The engine starts with its downloads suspended; Kotlin reads the queue as one JSON
// state, is told to read it again through DownloadHost.onNativeChanged(), starts the job or the
// service when something is pending, and lifts the suspension while it runs.
//
// A job can start the process with no UI, so the network policy the user chose is kept here too
// (no_backup/network-policy.json) and used when EngineHost makes the engine itself.

#include <android/log.h>
#include <jni.h>

#include <cstdint>
#include <iterator>
#include <string>

#include <nlohmann/json.hpp>

#include "app/android/native/AndroidHost.h"
#include "app/android/native/EngineHost.h"
#include "app/android/native/NetworkPolicyFile.h"
#include "engine/Public/Api/EngineApi.h"
#include "engine/Public/Api/Events.h"
#include "engine/Public/Core/Paths.h"

namespace unsignedhx::android {
namespace {

constexpr const char* Tag = "ytm.download";
constexpr const char* DownloadHostClass = "com/unsignedhub/unrecorded/DownloadHost";

jclass HostClass = nullptr; // global reference
jmethodID OnChangedId = nullptr;

/** Subscriptions live as long as the process, like the engine. */
struct HostState {
    EventSubscription ItemSub;
    EventSubscription ProgressSub;
    EventSubscription PolicySub;
};
HostState& State() {
    static HostState* Instance = new HostState(); // leaked: engine threads may call in at exit
    return *Instance;
}

/** Runs on engine threads; Kotlin coalesces the calls on its main thread. */
void NotifyKotlin() {
    if (!HostClass || !OnChangedId) return;
    JNIEnv* Env = AttachedThreadEnv();
    if (!Env) return;
    Env->CallStaticVoidMethod(HostClass, OnChangedId);
    if (Env->ExceptionCheck()) {
        Env->ExceptionDescribe();
        Env->ExceptionClear();
    }
}

void OnEngineReady(Engine& E) {
    HostState& S = State();
    S.ItemSub = E.Events().Subscribe<Events::DownloadItemChanged>([](const Events::DownloadItemChanged&) { NotifyKotlin(); });
    S.ProgressSub = E.Events().Subscribe<Events::DownloadProgressChanged>([](const Events::DownloadProgressChanged&) { NotifyKotlin(); });
    S.PolicySub = E.Events().Subscribe<Events::NetworkPolicyChanged>([&E](const Events::NetworkPolicyChanged&) {
        NetworkPolicyFile::Save(E.GetNetworkPolicySettings());
        NotifyKotlin();
    });
    NetworkPolicyFile::Save(E.GetNetworkPolicySettings());
    NotifyKotlin(); // downloads left over from the last process
}

// --- Natives ---

/** Creates the engine if the job started the process. Blocks: not on the main thread. */
jboolean NativeEnsureEngine(JNIEnv*, jclass) { return EngineHost::Get().EnsureEngine() ? JNI_TRUE : JNI_FALSE; }

jstring NativeState(JNIEnv* Env, jclass) {
    Engine* E = EngineHost::Get().GetEngine();
    nlohmann::json Out = {{"engine", E != nullptr}};
    if (E) {
        const DownloadSummary Summary = E->GetDownloadSummary();
        const NetworkPolicyDecision Policy = E->GetNetworkPolicy();
        Out["pending"] = Summary.Pending;
        Out["failed"] = Summary.Failed;
        Out["done"] = Summary.Batch.Done;
        Out["total"] = Summary.Batch.Total;
        Out["wifiOnly"] = E->GetNetworkPolicySettings().bDownloadsUnmeteredOnly;
        Out["waiting"] = !Policy.bDownloads;
        Out["offline"] = Policy.Kind == NetworkKind::Offline;
        if (Summary.Current) {
            Out["title"] = Summary.Current->Track.Title;
            Out["doneBytes"] = Summary.Current->DoneBytes;
            Out["totalBytes"] = Summary.Current->TotalBytes;
        }
    }
    // Titles are untrusted text: a bad byte must not throw, and NewStringUTF wants no 4-byte UTF-8,
    // so everything outside ASCII is escaped.
    return Env->NewStringUTF(Out.dump(-1, ' ', true, nlohmann::json::error_handler_t::replace).c_str());
}

void NativeSetAllowed(JNIEnv*, jclass, const jboolean bAllowed) {
    Engine* E = EngineHost::Get().GetEngine();
    if (!E) return;
    __android_log_print(ANDROID_LOG_INFO, Tag, "downloads %s", bAllowed ? "allowed" : "suspended");
    E->SetDownloadsSuspended(bAllowed != JNI_TRUE);
}

void NativeCancel(JNIEnv*, jclass) {
    if (Engine* E = EngineHost::Get().GetEngine()) E->CancelDownloads();
}

jboolean NativeEnableFixtures(JNIEnv*, jclass) { return EngineHost::Get().EnableFixtures(true) ? JNI_TRUE : JNI_FALSE; }
jboolean NativeQueueFixtures(JNIEnv*, jclass) { return EngineHost::Get().QueueFixtureDownloads() ? JNI_TRUE : JNI_FALSE; }
void NativeSetWifiOnly(JNIEnv*, jclass, const jboolean bWifiOnly) { EngineHost::Get().SetFixtureWifiOnly(bWifiOnly == JNI_TRUE); }

const JNINativeMethod Methods[] = {
    {"nativeEnsureEngine", "()Z", reinterpret_cast<void*>(&NativeEnsureEngine)},
    {"nativeState", "()Ljava/lang/String;", reinterpret_cast<void*>(&NativeState)},
    {"nativeSetAllowed", "(Z)V", reinterpret_cast<void*>(&NativeSetAllowed)},
    {"nativeCancel", "()V", reinterpret_cast<void*>(&NativeCancel)},
    {"nativeEnableFixtures", "()Z", reinterpret_cast<void*>(&NativeEnableFixtures)},
    {"nativeQueueFixtures", "()Z", reinterpret_cast<void*>(&NativeQueueFixtures)},
    {"nativeSetWifiOnly", "(Z)V", reinterpret_cast<void*>(&NativeSetWifiOnly)},
};

} // namespace

bool RegisterDownloadNatives(JNIEnv* Env) {
    jclass Local = Env->FindClass(DownloadHostClass);
    if (!Local) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "class %s not found", DownloadHostClass);
        return false;
    }
    HostClass = static_cast<jclass>(Env->NewGlobalRef(Local));
    Env->DeleteLocalRef(Local);
    OnChangedId = Env->GetStaticMethodID(HostClass, "onNativeChanged", "()V");
    if (!OnChangedId || Env->RegisterNatives(HostClass, Methods, static_cast<jint>(std::size(Methods))) != JNI_OK) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "RegisterNatives failed for %s", DownloadHostClass);
        return false;
    }
    EngineHost::Get().SetEngineReady(&OnEngineReady);
    return true;
}

} // namespace unsignedhx::android
