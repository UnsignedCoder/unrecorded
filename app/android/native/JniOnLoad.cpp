// JNI entry for libytm_engine.so (ADR-0286). Native methods are bound with RegisterNatives from
// JNI_OnLoad, not by exported Java_* names: a renamed Kotlin method then fails at load with a
// clear error instead of at its first call, and no JNI symbol is part of the library's exports.

#include <android/log.h>
#include <jni.h>

#include <iterator>
#include <string>

#include "app/android/native/EngineHost.h"

namespace {

using unsignedhx::android::EngineHost;

constexpr const char* Tag = "ytm.jni";
constexpr const char* EngineHostClass = "com/unsignedhub/unrecorded/EngineHost";

std::string ToUtf8(JNIEnv* Env, jstring Text) {
    if (!Text) return {};
    const char* Chars = Env->GetStringUTFChars(Text, nullptr);
    std::string Out = Chars ? Chars : "";
    if (Chars) Env->ReleaseStringUTFChars(Text, Chars);
    return Out;
}

void NativeInit(JNIEnv* Env, jclass, jstring FilesDir, jstring NoBackupDir, jstring CacheDir) {
    EngineHost::Get().InitialiseDirs(ToUtf8(Env, FilesDir), ToUtf8(Env, NoBackupDir), ToUtf8(Env, CacheDir));
}

void NativeAttach(JNIEnv* Env, jclass, jstring Who) {
    const std::string Name = ToUtf8(Env, Who);
    EngineHost::Get().Attach(Name.c_str());
}

jint NativeMainEntries(JNIEnv*, jclass) { return EngineHost::Get().Status().MainEntries; }

jstring NativeStatus(JNIEnv* Env, jclass) { return Env->NewStringUTF(EngineHost::Get().StatusLine().c_str()); }

const JNINativeMethod EngineHostMethods[] = {
    {"nativeInit", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V", reinterpret_cast<void*>(&NativeInit)},
    {"nativeAttach", "(Ljava/lang/String;)V", reinterpret_cast<void*>(&NativeAttach)},
    {"nativeMainEntries", "()I", reinterpret_cast<void*>(&NativeMainEntries)},
    {"nativeStatus", "()Ljava/lang/String;", reinterpret_cast<void*>(&NativeStatus)},
};

bool Register(JNIEnv* Env, const char* ClassName, const JNINativeMethod* Methods, jint Count) {
    jclass Class = Env->FindClass(ClassName);
    if (!Class) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "class %s not found", ClassName);
        return false;
    }
    const jint Result = Env->RegisterNatives(Class, Methods, Count);
    Env->DeleteLocalRef(Class);
    if (Result != JNI_OK) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "RegisterNatives failed for %s", ClassName);
        return false;
    }
    return true;
}

} // namespace

namespace unsignedhx::android {
/** Registers the AndroidHost natives (AndroidHostJni.cpp). */
bool RegisterAndroidHostNatives(JavaVM* Vm, JNIEnv* Env);
/** Registers the EngineSession natives (PlaybackJni.cpp). */
bool RegisterPlaybackNatives(JNIEnv* Env);
/** Registers the Diagnostics natives (DiagnosticsJni.cpp, 14.2.5). */
bool RegisterDiagnosticsNatives(JNIEnv* Env);
/** Registers the WebView natives and the sign-in/fallback hooks (WebJni.cpp). */
bool RegisterWebNatives(JNIEnv* Env);
/** Registers the DownloadHost natives (DownloadJni.cpp, 14.7.2). */
bool RegisterDownloadNatives(JNIEnv* Env);
} // namespace unsignedhx::android

extern "C" YTM_HOST_API jint JNI_OnLoad(JavaVM* Vm, void*) {
    JNIEnv* Env = nullptr;
    if (Vm->GetEnv(reinterpret_cast<void**>(&Env), JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;
    if (!Register(Env, EngineHostClass, EngineHostMethods, static_cast<jint>(std::size(EngineHostMethods)))) return JNI_ERR;
    if (!unsignedhx::android::RegisterAndroidHostNatives(Vm, Env)) return JNI_ERR;
    if (!unsignedhx::android::RegisterPlaybackNatives(Env)) return JNI_ERR;
    if (!unsignedhx::android::RegisterDiagnosticsNatives(Env)) return JNI_ERR;
    if (!unsignedhx::android::RegisterWebNatives(Env)) return JNI_ERR;
    if (!unsignedhx::android::RegisterDownloadNatives(Env)) return JNI_ERR;
    __android_log_print(ANDROID_LOG_INFO, Tag, "libytm_engine.so loaded; natives registered");
    return JNI_VERSION_1_6;
}
