// The two WebViews over JNI (ROADMAP 14.4, ADR-0258, ADR-0347, ADR-0349): natives and upcalls of
// com.unsignedhub.unrecorded.WebBridge (WebBridge.kt).
//  - Policy: the shared C++ allowlists and the fallback's controller script, so Kotlin never keeps
//    its own copy.
//  - Sign-in: PlatformLogin's launcher (LoginActivity) and profile wiper (WebProfile), and the
//    deliveries from LoginActivity (Cookie header, cookies.txt bytes).
//  - Fallback: FallbackViewHost's view (FallbackPlayer) and its inbound page messages.
//
// Secrets: the Cookie header and the cookies.txt bytes are copied once into native buffers that are
// zeroed after the hand-off; nothing here logs them.

#include <android/log.h>
#include <jni.h>

#include <chrono>
#include <iterator>
#include <memory>
#include <string>

#include "engine/Public/Auth/LoginWindow.h"
#include "engine/Public/Auth/PlatformLogin.h"
#include "engine/Public/Crypto/SecureMemory.h"
#include "engine/Public/Playback/FallbackBackend.h"
#include "engine/Public/Playback/FallbackView.h"

namespace unsignedhx::android {

/** AndroidHostJni.cpp: this thread's JNIEnv (attached on first use, detached at thread exit). */
JNIEnv* AttachedThreadEnv();
/** WebSelfTest.cpp: binds the debug-only self-test natives when those classes are in the APK. */
void RegisterWebSelfTestNatives(JNIEnv* Env);

namespace {

constexpr const char* Tag = "ytm.web";
constexpr const char* BridgeClassName = "com/unsignedhub/unrecorded/WebBridge";

// WebBridge.kt's delivery results.
constexpr jint Delivered = 0;
constexpr jint NoSession = 1;
constexpr jint Refused = 2;
constexpr jint NotACookieFile = 3;

jclass BridgeClass = nullptr; // global reference, kept for the process lifetime

struct Upcalls {
    jmethodID LaunchLogin = nullptr;
    jmethodID WipeProfile = nullptr;
    jmethodID CloseLogin = nullptr;
    jmethodID FallbackOpen = nullptr;
    jmethodID FallbackNavigate = nullptr;
    jmethodID FallbackPost = nullptr;
    jmethodID FallbackClose = nullptr;
} Ids;

std::string ToUtf8(JNIEnv* Env, jstring Text) {
    if (!Text) return {};
    const char* Chars = Env->GetStringUTFChars(Text, nullptr);
    std::string Out = Chars ? Chars : "";
    if (Chars) Env->ReleaseStringUTFChars(Text, Chars);
    return Out;
}

/** Calls a static boolean upcall; false if the thread can't reach Java or Kotlin threw. */
bool CallBool(jmethodID Method, auto... Args) {
    JNIEnv* Env = AttachedThreadEnv();
    if (!Env || !Method) return false;
    const jboolean Result = Env->CallStaticBooleanMethod(BridgeClass, Method, Args...);
    if (Env->ExceptionCheck()) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "WebBridge upcall threw");
        return false;
    }
    return Result == JNI_TRUE;
}

/** Calls a static int upcall; -1 if the thread can't reach Java or Kotlin threw. */
int CallInt(jmethodID Method, auto... Args) {
    JNIEnv* Env = AttachedThreadEnv();
    if (!Env || !Method) return -1;
    const jint Result = Env->CallStaticIntMethod(BridgeClass, Method, Args...);
    if (Env->ExceptionCheck()) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "WebBridge upcall threw");
        return -1;
    }
    return Result;
}

void CallVoidWithString(jmethodID Method, const std::string& Text) {
    JNIEnv* Env = AttachedThreadEnv();
    if (!Env || !Method) return;
    jstring Arg = Env->NewStringUTF(Text.c_str());
    if (!Arg) {
        Env->ExceptionClear();
        return;
    }
    Env->CallStaticVoidMethod(BridgeClass, Method, Arg);
    if (Env->ExceptionCheck()) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "WebBridge upcall threw");
    }
    Env->DeleteLocalRef(Arg);
}

/** FallbackPlayer.kt behind FallbackViewHost. */
class JniFallbackView final : public IFallbackView {
public:
    FallbackViewOpen Open() override {
        // FallbackPlayer.open(): 0 opened, 2 WebView too old, anything else (or a failed call) unavailable.
        switch (CallInt(Ids.FallbackOpen)) {
        case 0: return FallbackViewOpen::Opened;
        case 2: return FallbackViewOpen::Outdated;
        default: return FallbackViewOpen::Unavailable;
        }
    }
    void Navigate(const std::string& Url) override { CallVoidWithString(Ids.FallbackNavigate, Url); }
    void PostToPage(const std::string& Json) override { CallVoidWithString(Ids.FallbackPost, Json); }
    void Close() override {
        JNIEnv* Env = AttachedThreadEnv();
        if (!Env || !Ids.FallbackClose) return;
        Env->CallStaticVoidMethod(BridgeClass, Ids.FallbackClose);
        if (Env->ExceptionCheck()) Env->ExceptionClear();
    }
};

// --- Policy ---

jboolean NativeLoginNavigation(JNIEnv* Env, jclass, jstring Url) { return IsAllowedLoginNavigation(ToUtf8(Env, Url)) ? JNI_TRUE : JNI_FALSE; }
jboolean NativeAllowedRequest(JNIEnv* Env, jclass, jstring Url) { return FallbackProtocol::IsAllowedRequest(ToUtf8(Env, Url)) ? JNI_TRUE : JNI_FALSE; }
jboolean NativeFallbackNavigation(JNIEnv* Env, jclass, jstring Url) { return FallbackProtocol::IsAllowedNavigation(ToUtf8(Env, Url)) ? JNI_TRUE : JNI_FALSE; }
jstring NativeControllerScript(JNIEnv* Env, jclass) { return Env->NewStringUTF(std::string(FallbackProtocol::ControllerScript()).c_str()); }

// --- Sign-in ---

jboolean NativeLoginWaiting(JNIEnv*, jclass) { return PlatformLogin::Get().IsWaiting() ? JNI_TRUE : JNI_FALSE; }
jint NativeLoginMode(JNIEnv*, jclass) { return static_cast<jint>(PlatformLogin::Get().GetWaitingMode()); }

jint DeliveryCode(const Result<void>& R) {
    if (R) return Delivered;
    switch (R.error().Code) {
        case ErrorCode::NotSignedIn: return NoSession;
        case ErrorCode::ParseError: return NotACookieFile;
        default: return Refused;
    }
}

jint NativeDeliverCookieHeader(JNIEnv* Env, jclass, jstring Header) {
    std::string Copy = ToUtf8(Env, Header);
    const Result<void> R = PlatformLogin::Get().DeliverCookieHeader(Copy);
    SecureMemory::Zero(Copy.data(), Copy.size());
    return DeliveryCode(R);
}

jint NativeDeliverCookiesFile(JNIEnv* Env, jclass, jbyteArray Content) {
    if (!Content) return Refused;
    const jsize Length = Env->GetArrayLength(Content);
    if (static_cast<std::size_t>(Length) > PlatformLogin::MaxCookiesFileBytes) return NotACookieFile;
    std::string Copy(static_cast<std::size_t>(Length), '\0');
    Env->GetByteArrayRegion(Content, 0, Length, reinterpret_cast<jbyte*>(Copy.data()));
    const auto Now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const Result<void> R = PlatformLogin::Get().DeliverCookiesFile(Copy, Now);
    SecureMemory::Zero(Copy.data(), Copy.size());
    return DeliveryCode(R);
}

void NativeCancelLogin(JNIEnv*, jclass) { PlatformLogin::Get().Cancel(); }

// --- Fallback ---

void NativeSetForeground(JNIEnv*, jclass, jboolean bForeground) { FallbackViewHost::Get().SetForeground(bForeground == JNI_TRUE); }

void NativeSetViewAvailable(JNIEnv*, jclass, jboolean bAvailable) {
    FallbackViewHost::Get().SetView(bAvailable == JNI_TRUE ? std::make_shared<JniFallbackView>() : nullptr);
}

jboolean NativeOnPageMessage(JNIEnv* Env, jclass, jstring Origin, jboolean bMainFrame, jstring Json) {
    return FallbackViewHost::Get().OnPageMessage(ToUtf8(Env, Origin), bMainFrame == JNI_TRUE, ToUtf8(Env, Json)) ? JNI_TRUE : JNI_FALSE;
}

jmethodID StaticMethod(JNIEnv* Env, const char* Name, const char* Signature) {
    jmethodID Id = Env->GetStaticMethodID(BridgeClass, Name, Signature);
    if (!Id) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "WebBridge.%s%s not found", Name, Signature);
    }
    return Id;
}

} // namespace

bool RegisterWebNatives(JNIEnv* Env) {
    jclass Local = Env->FindClass(BridgeClassName);
    if (!Local) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "class %s not found", BridgeClassName);
        return false;
    }
    BridgeClass = static_cast<jclass>(Env->NewGlobalRef(Local));
    Env->DeleteLocalRef(Local);
    Ids.LaunchLogin = StaticMethod(Env, "launchLogin", "(I)Z");
    Ids.WipeProfile = StaticMethod(Env, "wipeProfile", "()Z");
    Ids.CloseLogin = StaticMethod(Env, "closeLogin", "()V");
    Ids.FallbackOpen = StaticMethod(Env, "fallbackOpen", "()I");
    Ids.FallbackNavigate = StaticMethod(Env, "fallbackNavigate", "(Ljava/lang/String;)V");
    Ids.FallbackPost = StaticMethod(Env, "fallbackPost", "(Ljava/lang/String;)V");
    Ids.FallbackClose = StaticMethod(Env, "fallbackClose", "()V");
    if (!Ids.LaunchLogin || !Ids.WipeProfile || !Ids.CloseLogin || !Ids.FallbackOpen || !Ids.FallbackNavigate || !Ids.FallbackPost || !Ids.FallbackClose) {
        return false;
    }
    const JNINativeMethod Natives[] = {
        {"nativeLoginNavigation", "(Ljava/lang/String;)Z", reinterpret_cast<void*>(&NativeLoginNavigation)},
        {"nativeAllowedRequest", "(Ljava/lang/String;)Z", reinterpret_cast<void*>(&NativeAllowedRequest)},
        {"nativeFallbackNavigation", "(Ljava/lang/String;)Z", reinterpret_cast<void*>(&NativeFallbackNavigation)},
        {"nativeControllerScript", "()Ljava/lang/String;", reinterpret_cast<void*>(&NativeControllerScript)},
        {"nativeLoginWaiting", "()Z", reinterpret_cast<void*>(&NativeLoginWaiting)},
        {"nativeLoginMode", "()I", reinterpret_cast<void*>(&NativeLoginMode)},
        {"nativeDeliverCookieHeader", "(Ljava/lang/String;)I", reinterpret_cast<void*>(&NativeDeliverCookieHeader)},
        {"nativeDeliverCookiesFile", "([B)I", reinterpret_cast<void*>(&NativeDeliverCookiesFile)},
        {"nativeCancelLogin", "()V", reinterpret_cast<void*>(&NativeCancelLogin)},
        {"nativeSetForeground", "(Z)V", reinterpret_cast<void*>(&NativeSetForeground)},
        {"nativeSetViewAvailable", "(Z)V", reinterpret_cast<void*>(&NativeSetViewAvailable)},
        {"nativeOnPageMessage", "(Ljava/lang/String;ZLjava/lang/String;)Z", reinterpret_cast<void*>(&NativeOnPageMessage)},
    };
    if (Env->RegisterNatives(BridgeClass, Natives, static_cast<jint>(std::size(Natives))) != JNI_OK) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "RegisterNatives failed for WebBridge");
        return false;
    }
    PlatformLogin::Get().SetLauncher([](const PlatformLoginMode Mode) { return CallBool(Ids.LaunchLogin, static_cast<jint>(Mode)); });
    PlatformLogin::Get().SetProfileWiper([] { return CallBool(Ids.WipeProfile); });
    PlatformLogin::Get().SetCloser([] {
        JNIEnv* Env = AttachedThreadEnv();
        if (!Env) return;
        Env->CallStaticVoidMethod(BridgeClass, Ids.CloseLogin);
        if (Env->ExceptionCheck()) Env->ExceptionClear();
    });
    RegisterWebSelfTestNatives(Env);
    return true;
}

} // namespace unsignedhx::android
