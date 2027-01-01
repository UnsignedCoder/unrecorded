// libytm_jsbox.so: the native half of JsBoxService (ADR-0255, ADR-0337), loaded only in the
// isolated `:jsbox` process (and preloaded by the app zygote). One call reaches it:
// JsBoxService.nativeAttach(fd, dataDir), made once per process when the engine's socket arrives
// over binder. It installs the seccomp baseline, then serves the shared loop (JsBoxLoop.h) on a
// thread with a 32 MB stack, and ends the process when the engine closes its end.
//
// Natives are bound with RegisterNatives from JNI_OnLoad (ADR-0286): no exported Java_* names.

#include <android/log.h>
#include <jni.h>
#include <pthread.h>
#include <unistd.h>

#include <atomic>
#include <string>

#include "jsbox/Android/Seccomp.h"
#include "jsbox/JsBoxLoop.h"

namespace {

using namespace unsignedhx::jsbox;

constexpr const char* Tag = "ytm.jsbox";
constexpr const char* ServiceClass = "com/unsignedhub/unrecorded/JsBoxService";

// JsBoxService.kt's ATTACH_* values.
constexpr jint AttachOk = 0;           // attached, seccomp baseline in
constexpr jint AttachNoFilter = 1;     // attached on process isolation alone (the kernel refused the filter)
constexpr jint AttachRefused = 2;      // a second attach, or a bad fd: the box serves one engine socket only
constexpr jint AttachFailed = 3;       // no thread for the loop

/** The loop's own native stack; QuickJS's stack cap (16 MB) stays well under it. */
constexpr std::size_t LoopStackBytes = 32u * 1024 * 1024;

std::atomic<bool> bAttached{false};

struct LoopArgs {
    int Fd = -1;
    std::string DataDir;
};

void* LoopMain(void* Raw) {
    const LoopArgs* Args = static_cast<LoopArgs*>(Raw);
    LoopOptions Options;
    // A phone: the measured 176 MB preprocessing peak plus room, not the desktop's 384 MB (ADR-0337).
    Options.MemoryLimitBytes = 256ull * 1024 * 1024;
    Options.MaxStackBytes = 16ull * 1024 * 1024;
    Options.WatchdogGrace = std::chrono::milliseconds(1000);
    const std::string DataDir = Args->DataDir;
    Options.Describe = [DataDir] { return DescribeIsolation(DataDir); };
#ifndef NDEBUG
    Options.bTestOps = true; // the self-test's "stall" op (HostSelfTest.cpp); never in release builds
#endif
    const int Code = RunJsBoxLoop(Args->Fd, Options);
    __android_log_print(ANDROID_LOG_INFO, Tag, "engine socket closed (loop %d); process ends", Code);
    // One socket per process: when the engine is done (idle, overrun, reset of the engine), so is the box.
    _exit(Code);
}

jint NativeAttach(JNIEnv* Env, jclass, const jint Fd, jstring DataDir) {
    if (Fd < 0) {
        return AttachRefused;
    }
    if (bAttached.exchange(true)) {
        close(Fd);
        __android_log_print(ANDROID_LOG_WARN, Tag, "second attach refused");
        return AttachRefused;
    }
    auto* Args = new LoopArgs{Fd, {}}; // owned by the loop thread for the process lifetime
    if (DataDir) {
        const char* Chars = Env->GetStringUTFChars(DataDir, nullptr);
        if (Chars) {
            Args->DataDir = Chars;
            Env->ReleaseStringUTFChars(DataDir, Chars);
        }
    }
    // Before any JavaScript: the filter covers the loop thread and every thread already running.
    const int FilterError = InstallBaselineFilter();
    if (FilterError != 0) {
        // ADR-0255: the isolated process stays the boundary when a release refuses the filter.
        __android_log_print(ANDROID_LOG_ERROR, Tag, "seccomp baseline not installed (errno %d); running on process isolation alone", FilterError);
    }
    pthread_attr_t Attr;
    pthread_attr_init(&Attr);
    pthread_attr_setstacksize(&Attr, LoopStackBytes);
    pthread_attr_setdetachstate(&Attr, PTHREAD_CREATE_DETACHED);
    pthread_t Thread;
    const int Created = pthread_create(&Thread, &Attr, &LoopMain, Args);
    pthread_attr_destroy(&Attr);
    if (Created != 0) {
        close(Fd);
        delete Args;
        __android_log_print(ANDROID_LOG_ERROR, Tag, "no loop thread (%d)", Created);
        return AttachFailed;
    }
    __android_log_print(ANDROID_LOG_INFO, Tag, "attached; uid %d, seccomp baseline %s", static_cast<int>(getuid()), FilterError == 0 ? "in" : "missing");
    return FilterError == 0 ? AttachOk : AttachNoFilter;
}

} // namespace

extern "C" __attribute__((visibility("default"))) jint JNI_OnLoad(JavaVM* Vm, void*) {
    JNIEnv* Env = nullptr;
    if (Vm->GetEnv(reinterpret_cast<void**>(&Env), JNI_VERSION_1_6) != JNI_OK) {
        return JNI_ERR;
    }
    jclass Class = Env->FindClass(ServiceClass);
    if (!Class) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "class %s not found", ServiceClass);
        return JNI_ERR;
    }
    const JNINativeMethod Methods[] = {
        {"nativeAttach", "(ILjava/lang/String;)I", reinterpret_cast<void*>(&NativeAttach)},
    };
    const jint Registered = Env->RegisterNatives(Class, Methods, 1);
    Env->DeleteLocalRef(Class);
    if (Registered != JNI_OK) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "RegisterNatives failed for JsBoxService");
        return JNI_ERR;
    }
    return JNI_VERSION_1_6;
}
