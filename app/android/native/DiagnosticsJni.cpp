// The native half of Diagnostics.kt (ROADMAP 14.2.5, ADR-0322, ADR-0323): exit traces turned into
// report text (CrashTrace), the redacted diagnostic bundle (DiagnosticBundle, as on the desktop),
// and, for debug builds, a deliberate native crash to test the exit-info reader with.

#include <android/log.h>
#include <jni.h>

#include <csignal>
#include <filesystem>
#include <iterator>
#include <string>
#include <vector>

#include "engine/Public/Core/Logger.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Core/Version.h"
#include "engine/Public/Diagnostics/CrashTrace.h"
#include "engine/Public/Diagnostics/DiagnosticBundle.h"

namespace unsignedhx::android {
namespace {

constexpr const char* Tag = "ytm.diag";
constexpr const char* DiagnosticsClass = "com/unsignedhub/unrecorded/Diagnostics";

std::string ToUtf8(JNIEnv* Env, jstring Text) {
    if (!Text) return {};
    const char* Chars = Env->GetStringUTFChars(Text, nullptr);
    std::string Out = Chars ? Chars : "";
    if (Chars) Env->ReleaseStringUTFChars(Text, Chars);
    return Out;
}

/** Modified UTF-8 can't carry every byte sequence: anything outside printable ASCII and newlines becomes '?'. */
jstring ToJava(JNIEnv* Env, const std::string& Text) {
    std::string Safe = Text;
    for (char& C : Safe) {
        const auto U = static_cast<unsigned char>(C);
        if (U >= 0x80 || (U < 0x20 && C != '\n' && C != '\t')) C = '?';
    }
    return Env->NewStringUTF(Safe.c_str());
}

jstring NativeSummariseTrace(JNIEnv* Env, jclass, jint Kind, jbyteArray Trace) {
    std::vector<std::uint8_t> Bytes;
    if (Trace) {
        const jsize Size = Env->GetArrayLength(Trace);
        if (static_cast<std::size_t>(Size) <= CrashTrace::MaxTombstoneBytes) {
            Bytes.resize(static_cast<std::size_t>(Size));
            Env->GetByteArrayRegion(Trace, 0, Size, reinterpret_cast<jbyte*>(Bytes.data()));
        } else {
            return ToJava(Env, "The trace was too large to read.\n");
        }
    }
    return ToJava(Env, CrashTrace::Summarise(Kind, Bytes));
}

/** Writes the bundle into OutDir; returns its path, or "" on failure. About is [label, value, label, value, ...]. */
jstring NativeWriteBundle(JNIEnv* Env, jclass, jstring OutDir, jstring CrashDir, jobjectArray About) {
    Logger::GetLogger().Flush(); // this session's Info lines are still buffered (only Warning+ flush at once)
    DiagnosticBundle::Request Request;
    Request.LogsDir = Paths::GetLogsDir();
    Request.CrashDir = std::filesystem::path(ToUtf8(Env, CrashDir));
    Request.OutputFolder = std::filesystem::path(ToUtf8(Env, OutDir));
    Request.About.emplace_back("Engine", EngineVersion);
    if (About) {
        const jsize Count = Env->GetArrayLength(About);
        for (jsize I = 0; I + 1 < Count; I += 2) {
            auto Label = static_cast<jstring>(Env->GetObjectArrayElement(About, I));
            auto Value = static_cast<jstring>(Env->GetObjectArrayElement(About, I + 1));
            Request.About.emplace_back(ToUtf8(Env, Label), ToUtf8(Env, Value));
            Env->DeleteLocalRef(Label);
            Env->DeleteLocalRef(Value);
        }
    }
    // No account is known to the host yet (sign-in is 14.4); the fixed rules still apply, and the
    // app's own folders are masked as <app-data> (BundleRedactor).
    Request.SettingsSummary = "(the phone's settings summary arrives with the settings screens, 14.6)";
    Logger::GetLogger().Flush();
    Result<std::filesystem::path> Written = DiagnosticBundle::Write(Request);
    if (!Written) {
        YTM_LOG(LogCore, Warning, "Diagnostic bundle failed: {}", Written.error().Message);
        return Env->NewStringUTF("");
    }
    return Env->NewStringUTF(Written->string().c_str());
}

/** Debug builds only (Diagnostics.kt checks): a real SIGSEGV, so the exit-info reader has a tombstone to read. */
void NativeCrashForTest(JNIEnv*, jclass) {
    __android_log_print(ANDROID_LOG_WARN, Tag, "deliberate native crash (debug test)");
    volatile int* Null = nullptr;
    *Null = 42;
    std::raise(SIGSEGV);
}

const JNINativeMethod DiagnosticsMethods[] = {
    {"nativeSummariseTrace", "(I[B)Ljava/lang/String;", reinterpret_cast<void*>(&NativeSummariseTrace)},
    {"nativeWriteBundle", "(Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;)Ljava/lang/String;", reinterpret_cast<void*>(&NativeWriteBundle)},
    {"nativeCrashForTest", "()V", reinterpret_cast<void*>(&NativeCrashForTest)},
};

} // namespace

/** Registers the Diagnostics natives (called from JNI_OnLoad). */
bool RegisterDiagnosticsNatives(JNIEnv* Env) {
    jclass Class = Env->FindClass(DiagnosticsClass);
    if (!Class) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "class %s not found", DiagnosticsClass);
        return false;
    }
    const jint Result = Env->RegisterNatives(Class, DiagnosticsMethods, static_cast<jint>(std::size(DiagnosticsMethods)));
    Env->DeleteLocalRef(Class);
    if (Result != JNI_OK) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "RegisterNatives failed for %s", DiagnosticsClass);
        return false;
    }
    return true;
}

} // namespace unsignedhx::android
