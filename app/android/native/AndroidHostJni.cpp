// AndroidHost over JNI (ROADMAP 14.2.2, ADR-0251, ADR-0293): IAndroidHost implemented by calls to
// the static methods of com.unsignedhub.unrecorded.AndroidHost (AndroidHost.kt). The Kotlin side
// answers in fixed shapes with a status byte first, so no Java exception crosses into native code;
// any exception that still escapes is cleared here and reported as a DeviceError.
//
// Secrets: Seal/Open move plaintext through Java byte arrays. Nothing here logs them, and the
// arrays this file creates or receives are zeroed before they are released.

#include "app/android/native/AndroidHost.h"

#include <android/log.h>
#include <jni.h>
#include <pthread.h>
#include <unistd.h>

#include <charconv>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace unsignedhx::android {

/** HostSelfTest.cpp: binds the debug-only self-test natives when that class is in the APK. */
void RegisterHostSelfTestNatives(JNIEnv* Env);
/** This thread's JNIEnv, attaching a native thread on first use (WebJni.cpp shares it, so one key detaches). */
JNIEnv* AttachedThreadEnv();

namespace {

constexpr const char* Tag = "ytm.host";
constexpr const char* HostClassName = "com/unsignedhub/unrecorded/AndroidHost";

// AndroidHost.kt's STATUS_* and NET_* values.
constexpr int StatusOk = 0;
constexpr int StatusNotFound = 1;
constexpr int StatusCrypto = 2;
constexpr int StatusInvalid = 4;
// JsBoxService.kt's ATTACH_* values, plus AndroidHost.kt's JSBOX_BIND_TIMEOUT.
constexpr int JsBoxAttachOk = 0;
constexpr int JsBoxAttachNoFilter = 1;
constexpr int JsBoxAttachRefused = 2;
constexpr int JsBoxBindTimeout = 4;
constexpr int NetOnline = 1;
constexpr int NetValidated = 2;
constexpr int NetUnmetered = 4;
constexpr int NetDataSaver = 8;
constexpr std::size_t IvBytes = 12;
constexpr std::size_t TagBytes = 16;

JavaVM* Vm = nullptr;
jclass HostClass = nullptr; // global reference, kept for the process lifetime

struct MethodIds {
    jmethodID Seal = nullptr;
    jmethodID Open = nullptr;
    jmethodID DeleteKey = nullptr;
    jmethodID CurrentNetwork = nullptr;
    jmethodID DefaultProxy = nullptr;
    jmethodID SystemCaRoots = nullptr;
    jmethodID RecentExitReasons = nullptr;
    jmethodID AttachJsBox = nullptr;
    jmethodID DetachJsBox = nullptr;
} Ids;

pthread_key_t DetachKey;
std::once_flag DetachKeyOnce;

/** This thread's JNIEnv, attaching a native thread on first use; it detaches when the thread exits. */
JNIEnv* ThreadEnv() {
    if (!Vm) return nullptr;
    JNIEnv* Env = nullptr;
    const jint Got = Vm->GetEnv(reinterpret_cast<void**>(&Env), JNI_VERSION_1_6);
    if (Got == JNI_OK) return Env;
    if (Got != JNI_EDETACHED) return nullptr;
    JavaVMAttachArgs Args{JNI_VERSION_1_6, "ytm-engine", nullptr};
    if (Vm->AttachCurrentThread(&Env, &Args) != JNI_OK) return nullptr;
    std::call_once(DetachKeyOnce, [] { pthread_key_create(&DetachKey, [](void*) { Vm->DetachCurrentThread(); }); });
    pthread_setspecific(DetachKey, Env);
    return Env;
}

/** Engine threads live long: every call gets its own local-reference frame. */
class LocalFrame {
public:
    explicit LocalFrame(JNIEnv* Env) : Env(Env) { bOk = Env->PushLocalFrame(32) == JNI_OK; }
    ~LocalFrame() {
        if (bOk) Env->PopLocalFrame(nullptr);
    }
    LocalFrame(const LocalFrame&) = delete;
    LocalFrame& operator=(const LocalFrame&) = delete;
    bool Ok() const { return bOk; }

private:
    JNIEnv* Env;
    bool bOk = false;
};

bool Threw(JNIEnv* Env) {
    if (!Env->ExceptionCheck()) return false;
    Env->ExceptionClear(); // never ExceptionDescribe: a message could quote an argument
    return true;
}

jbyteArray ToJava(JNIEnv* Env, std::span<const std::uint8_t> Bytes) {
    jbyteArray Out = Env->NewByteArray(static_cast<jsize>(Bytes.size()));
    if (Out && !Bytes.empty()) Env->SetByteArrayRegion(Out, 0, static_cast<jsize>(Bytes.size()), reinterpret_cast<const jbyte*>(Bytes.data()));
    return Out;
}

std::vector<std::uint8_t> FromJava(JNIEnv* Env, jbyteArray Array) {
    std::vector<std::uint8_t> Out;
    if (!Array) return Out;
    Out.resize(static_cast<std::size_t>(Env->GetArrayLength(Array)));
    if (!Out.empty()) Env->GetByteArrayRegion(Array, 0, static_cast<jsize>(Out.size()), reinterpret_cast<jbyte*>(Out.data()));
    return Out;
}

/** Overwrites a Java array that held a secret before the GC gets it. */
void Wipe(JNIEnv* Env, jbyteArray Array) {
    if (!Array) return;
    const jsize Size = Env->GetArrayLength(Array);
    if (Size <= 0) return;
    std::vector<jbyte> Zeros(static_cast<std::size_t>(Size), 0);
    Env->SetByteArrayRegion(Array, 0, Size, Zeros.data());
}

std::string FromJava(JNIEnv* Env, jstring Text) {
    if (!Text) return {};
    const char* Chars = Env->GetStringUTFChars(Text, nullptr);
    std::string Out = Chars ? Chars : "";
    if (Chars) Env->ReleaseStringUTFChars(Text, Chars);
    return Out;
}

Error StatusError(const int Status, const char* What) {
    switch (Status) {
        case StatusNotFound: return Error{ErrorCode::NotFound, std::string(What) + ": key not found or invalidated"};
        case StatusCrypto: return Error{ErrorCode::CryptoError, std::string(What) + ": authentication failed"};
        case StatusInvalid: return Error{ErrorCode::InvalidArgument, std::string(What) + ": invalid argument"};
        default: return Error{ErrorCode::DeviceError, std::string(What) + ": Keystore error"};
    }
}

HostNetworkState FromBits(const int Bits) {
    return HostNetworkState{.bOnline = (Bits & NetOnline) != 0,
                            .bValidated = (Bits & NetValidated) != 0,
                            .bUnmetered = (Bits & NetUnmetered) != 0,
                            .bDataSaver = (Bits & NetDataSaver) != 0};
}

class AndroidHostImpl final : public IAndroidHost {
public:
    Result<HostSealed> Seal(std::string_view KeyAlias, std::span<const std::uint8_t> Plaintext, std::span<const std::uint8_t> Aad) override {
        JNIEnv* Env = ThreadEnv();
        if (!Env) return MakeError(ErrorCode::DeviceError, "Seal: no JVM on this thread");
        LocalFrame Frame(Env);
        if (!Frame.Ok()) return MakeError(ErrorCode::DeviceError, "Seal: out of JNI references");
        jstring Alias = Env->NewStringUTF(std::string(KeyAlias).c_str());
        jbyteArray Plain = ToJava(Env, Plaintext);
        jbyteArray JAad = ToJava(Env, Aad);
        auto Out = static_cast<jbyteArray>(Env->CallStaticObjectMethod(HostClass, Ids.Seal, Alias, Plain, JAad));
        const bool bThrew = Threw(Env);
        Wipe(Env, Plain);
        if (bThrew || !Out) return MakeError(ErrorCode::DeviceError, "Seal: Keystore call failed");
        const std::vector<std::uint8_t> Bytes = FromJava(Env, Out);
        if (Bytes.empty()) return MakeError(ErrorCode::DeviceError, "Seal: empty answer");
        if (Bytes[0] != StatusOk) return std::unexpected(StatusError(Bytes[0], "Seal"));
        if (Bytes.size() < 2 + IvBytes + TagBytes || Bytes[1] > 2) return MakeError(ErrorCode::DeviceError, "Seal: malformed answer");
        HostSealed Sealed;
        Sealed.Level = static_cast<HostKeyLevel>(Bytes[1]);
        Sealed.Iv.assign(Bytes.begin() + 2, Bytes.begin() + 2 + IvBytes);
        Sealed.CiphertextWithTag.assign(Bytes.begin() + 2 + IvBytes, Bytes.end());
        return Sealed;
    }

    Result<std::vector<std::uint8_t>> Open(std::string_view KeyAlias, std::span<const std::uint8_t> Iv, std::span<const std::uint8_t> CiphertextWithTag,
                                           std::span<const std::uint8_t> Aad) override {
        JNIEnv* Env = ThreadEnv();
        if (!Env) return MakeError(ErrorCode::DeviceError, "Open: no JVM on this thread");
        LocalFrame Frame(Env);
        if (!Frame.Ok()) return MakeError(ErrorCode::DeviceError, "Open: out of JNI references");
        jstring Alias = Env->NewStringUTF(std::string(KeyAlias).c_str());
        auto Out = static_cast<jbyteArray>(
            Env->CallStaticObjectMethod(HostClass, Ids.Open, Alias, ToJava(Env, Iv), ToJava(Env, CiphertextWithTag), ToJava(Env, Aad)));
        if (Threw(Env) || !Out) return MakeError(ErrorCode::DeviceError, "Open: Keystore call failed");
        std::vector<std::uint8_t> Bytes = FromJava(Env, Out);
        Wipe(Env, Out);
        if (Bytes.empty()) return MakeError(ErrorCode::DeviceError, "Open: empty answer");
        if (Bytes[0] != StatusOk) return std::unexpected(StatusError(Bytes[0], "Open"));
        std::vector<std::uint8_t> Plain(Bytes.begin() + 1, Bytes.end());
        std::memset(Bytes.data(), 0, Bytes.size());
        return Plain;
    }

    Result<void> DeleteKey(std::string_view KeyAlias) override {
        JNIEnv* Env = ThreadEnv();
        if (!Env) return MakeError(ErrorCode::DeviceError, "DeleteKey: no JVM on this thread");
        LocalFrame Frame(Env);
        const jint Status = Env->CallStaticIntMethod(HostClass, Ids.DeleteKey, Env->NewStringUTF(std::string(KeyAlias).c_str()));
        if (Threw(Env)) return MakeError(ErrorCode::DeviceError, "DeleteKey: Keystore call failed");
        if (Status != StatusOk) return std::unexpected(StatusError(Status, "DeleteKey"));
        return {};
    }

    HostNetworkState CurrentNetwork() override {
        JNIEnv* Env = ThreadEnv();
        if (!Env) return {};
        const jint Bits = Env->CallStaticIntMethod(HostClass, Ids.CurrentNetwork);
        if (Threw(Env)) return {};
        return FromBits(Bits);
    }

    void SetNetworkListener(NetworkListener Listener) override {
        // Taking the dispatch lock waits for a running callback, as the interface promises.
        std::scoped_lock Lock(DispatchMutex);
        Current = std::move(Listener);
    }

    std::optional<HostProxy> DefaultProxy() override {
        JNIEnv* Env = ThreadEnv();
        if (!Env) return std::nullopt;
        LocalFrame Frame(Env);
        auto Array = static_cast<jobjectArray>(Env->CallStaticObjectMethod(HostClass, Ids.DefaultProxy));
        if (Threw(Env) || !Array) return std::nullopt;
        const jsize Count = Env->GetArrayLength(Array);
        if (Count < 3) return std::nullopt;
        HostProxy Proxy;
        Proxy.Host = FromJava(Env, static_cast<jstring>(Env->GetObjectArrayElement(Array, 0)));
        const std::string Port = FromJava(Env, static_cast<jstring>(Env->GetObjectArrayElement(Array, 1)));
        std::from_chars(Port.data(), Port.data() + Port.size(), Proxy.Port);
        Proxy.bPacOnly = FromJava(Env, static_cast<jstring>(Env->GetObjectArrayElement(Array, 2))) == "1";
        for (jsize I = 3; I < Count; ++I) {
            Proxy.Exclusions.push_back(FromJava(Env, static_cast<jstring>(Env->GetObjectArrayElement(Array, I))));
        }
        return Proxy;
    }

    Result<std::vector<std::vector<std::uint8_t>>> SystemCaRoots() override {
        JNIEnv* Env = ThreadEnv();
        if (!Env) return MakeError(ErrorCode::DeviceError, "SystemCaRoots: no JVM on this thread");
        // Up to a few hundred certificates: one frame for the array, one per element.
        LocalFrame Frame(Env);
        auto Array = static_cast<jobjectArray>(Env->CallStaticObjectMethod(HostClass, Ids.SystemCaRoots));
        if (Threw(Env) || !Array) return MakeError(ErrorCode::DeviceError, "SystemCaRoots: AndroidCAStore failed");
        std::vector<std::vector<std::uint8_t>> Roots;
        const jsize Count = Env->GetArrayLength(Array);
        Roots.reserve(static_cast<std::size_t>(Count));
        for (jsize I = 0; I < Count; ++I) {
            auto Der = static_cast<jbyteArray>(Env->GetObjectArrayElement(Array, I));
            Roots.push_back(FromJava(Env, Der));
            Env->DeleteLocalRef(Der);
        }
        return Roots;
    }

    Result<void> AttachJsBox(std::string_view InstanceName, const int SocketFd) override {
        // The host owns the fd from the call on: AndroidHost.attachJsBox adopts it at once.
        JNIEnv* Env = ThreadEnv();
        if (!Env) {
            if (SocketFd >= 0) close(SocketFd);
            return MakeError(ErrorCode::DeviceError, "AttachJsBox: no JVM on this thread");
        }
        LocalFrame Frame(Env);
        jstring Name = Frame.Ok() ? Env->NewStringUTF(std::string(InstanceName).c_str()) : nullptr;
        if (!Name) {
            Threw(Env);
            if (SocketFd >= 0) close(SocketFd);
            return MakeError(ErrorCode::DeviceError, "AttachJsBox: out of JNI references");
        }
        const jint Status = Env->CallStaticIntMethod(HostClass, Ids.AttachJsBox, Name, static_cast<jint>(SocketFd));
        if (Threw(Env)) return MakeError(ErrorCode::DeviceError, "AttachJsBox: the binding threw");
        switch (Status) {
            case JsBoxAttachOk: return {};
            case JsBoxAttachNoFilter:
                // ADR-0337: process isolation stays the boundary when a release refuses the filter.
                __android_log_print(ANDROID_LOG_WARN, Tag, "JS sandbox runs without its seccomp baseline (the kernel refused it)");
                return {};
            case JsBoxBindTimeout: return MakeError(ErrorCode::Timeout, "AttachJsBox: the isolated service did not connect");
            case JsBoxAttachRefused: return MakeError(ErrorCode::InvalidState, "AttachJsBox: the box refused the socket");
            default: return MakeError(ErrorCode::DeviceError, "AttachJsBox: could not bind the isolated service");
        }
    }

    void DetachJsBox(std::string_view InstanceName) override {
        JNIEnv* Env = ThreadEnv();
        if (!Env) return;
        LocalFrame Frame(Env);
        jstring Name = Frame.Ok() ? Env->NewStringUTF(std::string(InstanceName).c_str()) : nullptr;
        if (!Name) {
            Threw(Env);
            return;
        }
        Env->CallStaticVoidMethod(HostClass, Ids.DetachJsBox, Name);
        Threw(Env);
    }

    std::vector<HostExitReason> RecentExitReasons() override {
        std::vector<HostExitReason> Out;
        JNIEnv* Env = ThreadEnv();
        if (!Env) return Out;
        LocalFrame Frame(Env);
        auto Array = static_cast<jobjectArray>(Env->CallStaticObjectMethod(HostClass, Ids.RecentExitReasons));
        if (Threw(Env) || !Array) return Out;
        const jsize Count = Env->GetArrayLength(Array);
        for (jsize I = 0; I < Count; ++I) {
            const std::string Line = FromJava(Env, static_cast<jstring>(Env->GetObjectArrayElement(Array, I)));
            // "kind|timestampMs|status|description"; the description may itself contain '|'.
            const std::size_t A = Line.find('|');
            const std::size_t B = A == std::string::npos ? A : Line.find('|', A + 1);
            const std::size_t C = B == std::string::npos ? B : Line.find('|', B + 1);
            if (C == std::string::npos) continue;
            HostExitReason Reason;
            int Kind = 0;
            std::from_chars(Line.data(), Line.data() + A, Kind);
            Reason.Reason = Kind >= 0 && Kind <= 7 ? static_cast<HostExitReason::Kind>(Kind) : HostExitReason::Kind::Other;
            std::from_chars(Line.data() + A + 1, Line.data() + B, Reason.TimestampMs);
            std::from_chars(Line.data() + B + 1, Line.data() + C, Reason.Status);
            Reason.Description = Line.substr(C + 1);
            Out.push_back(std::move(Reason));
        }
        return Out;
    }

    /** From the Kotlin network callback (a Java thread). */
    void Dispatch(const HostNetworkState& State) {
        std::scoped_lock Lock(DispatchMutex);
        if (Current) Current(State);
    }

private:
    std::mutex DispatchMutex;
    NetworkListener Current;
};

std::shared_ptr<AndroidHostImpl> Instance;

void NativeNetworkChanged(JNIEnv*, jclass, const jint Bits) {
    if (Instance) Instance->Dispatch(FromBits(Bits));
}

jmethodID StaticMethod(JNIEnv* Env, const char* Name, const char* Signature) {
    jmethodID Id = Env->GetStaticMethodID(HostClass, Name, Signature);
    if (!Id) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "AndroidHost.%s%s not found", Name, Signature);
    }
    return Id;
}

} // namespace

std::shared_ptr<IAndroidHost> GetAndroidHost() { return Instance; }

JNIEnv* AttachedThreadEnv() { return ThreadEnv(); }

bool RegisterAndroidHostNatives(JavaVM* TheVm, JNIEnv* Env) {
    Vm = TheVm;
    jclass Local = Env->FindClass(HostClassName);
    if (!Local) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "class %s not found", HostClassName);
        return false;
    }
    HostClass = static_cast<jclass>(Env->NewGlobalRef(Local));
    Env->DeleteLocalRef(Local);
    Ids.Seal = StaticMethod(Env, "seal", "(Ljava/lang/String;[B[B)[B");
    Ids.Open = StaticMethod(Env, "open", "(Ljava/lang/String;[B[B[B)[B");
    Ids.DeleteKey = StaticMethod(Env, "deleteKey", "(Ljava/lang/String;)I");
    Ids.CurrentNetwork = StaticMethod(Env, "currentNetwork", "()I");
    Ids.DefaultProxy = StaticMethod(Env, "defaultProxy", "()[Ljava/lang/String;");
    Ids.SystemCaRoots = StaticMethod(Env, "systemCaRoots", "()[[B");
    Ids.RecentExitReasons = StaticMethod(Env, "recentExitReasons", "()[Ljava/lang/String;");
    Ids.AttachJsBox = StaticMethod(Env, "attachJsBox", "(Ljava/lang/String;I)I");
    Ids.DetachJsBox = StaticMethod(Env, "detachJsBox", "(Ljava/lang/String;)V");
    if (!Ids.Seal || !Ids.Open || !Ids.DeleteKey || !Ids.CurrentNetwork || !Ids.DefaultProxy || !Ids.SystemCaRoots || !Ids.RecentExitReasons ||
        !Ids.AttachJsBox || !Ids.DetachJsBox) {
        return false;
    }
    const JNINativeMethod Natives[] = {
        {"nativeNetworkChanged", "(I)V", reinterpret_cast<void*>(&NativeNetworkChanged)},
    };
    if (Env->RegisterNatives(HostClass, Natives, 1) != JNI_OK) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "RegisterNatives failed for AndroidHost");
        return false;
    }
    Instance = std::make_shared<AndroidHostImpl>();
    RegisterHostSelfTestNatives(Env);
    return true;
}

} // namespace unsignedhx::android
