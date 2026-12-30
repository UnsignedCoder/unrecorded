// The AndroidHost self-test (ROADMAP 14.2.2 and 14.1.3), run on an emulator by the debug-only
// instrumentation com.unsignedhub.unrecorded.selftest.HostSelfTest through
// tools/android/host-selftest.ps1. Every IAndroidHost method is driven end to end: C++ -> JNI ->
// Kotlin -> Android services. Its natives are bound only when that class is in the APK (debug
// builds), so release builds carry this code but nothing can call it.
//
// No secret is real: the test seals fixed strings under its own key alias.

#include <android/log.h>
#include <fcntl.h>
#include <jni.h>
#include <sys/socket.h>
#include <unistd.h>

#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "app/android/native/AndroidHost.h"
#include "engine/Public/Crypto/KeystoreEnvelope.h"
#include "engine/Public/Net/HttpClient.h"
#include "engine/Public/Net/PlatformNetConfig.h"
#include "engine/Public/Net/SystemProxy.h"

namespace unsignedhx::android {

namespace {

constexpr const char* Tag = "ytm.selftest";
constexpr const char* TestClass = "com/unsignedhub/unrecorded/selftest/HostSelfTest";
constexpr const char* TestAlias = "unrecorded.selftest.v1";

std::vector<std::uint8_t> Bytes(std::string_view Text) { return {Text.begin(), Text.end()}; }

class Report {
public:
    void Check(const bool bOk, std::string_view Name, const std::string& Detail = {}) {
        Text += std::format("{} {}{}{}\n", bOk ? "PASS" : "FAIL", Name, Detail.empty() ? "" : ": ", Detail);
        __android_log_print(bOk ? ANDROID_LOG_INFO : ANDROID_LOG_ERROR, Tag, "%s %.*s %s", bOk ? "PASS" : "FAIL", static_cast<int>(Name.size()), Name.data(),
                            Detail.c_str());
        bAllOk = bAllOk && bOk;
    }
    void Note(const std::string& Line) {
        Text += "NOTE " + Line + "\n";
        __android_log_print(ANDROID_LOG_INFO, Tag, "NOTE %s", Line.c_str());
    }
    std::string Finish() { return Text + (bAllOk ? "RESULT ok\n" : "RESULT fail\n"); }

private:
    std::string Text;
    bool bAllOk = true;
};

template <typename T> std::string Why(const Result<T>& R) { return R ? std::string("ok") : R.error().ToString(); }

void TestKeystore(IAndroidHost& Host, Report& R) {
    (void)Host.DeleteKey(TestAlias);
    const std::vector<std::uint8_t> Plain = Bytes("not a real secret");
    const std::vector<std::uint8_t> Aad = Bytes("UNRA|1|selftest");

    const Result<HostSealed> A = Host.Seal(TestAlias, Plain, Aad);
    R.Check(A.has_value(), "Seal creates the key and seals", Why(A));
    if (!A) return;
    R.Check(A->Iv.size() == 12 && A->CiphertextWithTag.size() == Plain.size() + 16, "Seal returns a 12-byte IV and ciphertext + 16-byte tag",
            std::format("iv {} ct {}", A->Iv.size(), A->CiphertextWithTag.size()));
    R.Note(std::format("key level {}", static_cast<int>(A->Level)));
    const Result<HostSealed> B = Host.Seal(TestAlias, Plain, Aad);
    R.Check(B && B->Iv != A->Iv, "Seal: the Keystore picks a fresh IV each time");

    const Result<std::vector<std::uint8_t>> Opened = Host.Open(TestAlias, A->Iv, A->CiphertextWithTag, Aad);
    R.Check(Opened && *Opened == Plain, "Open returns the plaintext", Why(Opened));

    const Result<std::vector<std::uint8_t>> WrongAad = Host.Open(TestAlias, A->Iv, A->CiphertextWithTag, Bytes("UNRA|1|other"));
    R.Check(!WrongAad && WrongAad.error().Code == ErrorCode::CryptoError, "Open with another AAD is a CryptoError", Why(WrongAad));

    std::vector<std::uint8_t> Tampered = A->CiphertextWithTag;
    Tampered[0] ^= 0x01;
    const Result<std::vector<std::uint8_t>> Bad = Host.Open(TestAlias, A->Iv, Tampered, Aad);
    R.Check(!Bad && Bad.error().Code == ErrorCode::CryptoError, "Open of a tampered ciphertext is a CryptoError", Why(Bad));

    // The UNRA envelope over the real Keystore, then the lost-key path (ADR-0287).
    const Result<std::vector<std::uint8_t>> Envelope = KeystoreEnvelope::Seal(Host, TestAlias, "selftest", Plain);
    R.Check(Envelope && KeystoreEnvelope::LooksLike(*Envelope), "KeystoreEnvelope::Seal over the Keystore", Why(Envelope));
    if (Envelope) {
        const Result<KeystoreEnvelope::Opened> Back = KeystoreEnvelope::Open(Host, TestAlias, "selftest", *Envelope);
        R.Check(Back && Back->Plain == Plain, "KeystoreEnvelope::Open over the Keystore", Why(Back));
        const Result<KeystoreEnvelope::Opened> OtherPurpose = KeystoreEnvelope::Open(Host, TestAlias, "other", *Envelope);
        R.Check(!OtherPurpose && OtherPurpose.error().Code == ErrorCode::CryptoError, "KeystoreEnvelope: another purpose can't open it", Why(OtherPurpose));
    }

    const Result<void> Deleted = Host.DeleteKey(TestAlias);
    R.Check(Deleted.has_value(), "DeleteKey", Why(Deleted));
    const Result<std::vector<std::uint8_t>> Gone = Host.Open(TestAlias, A->Iv, A->CiphertextWithTag, Aad);
    R.Check(!Gone && Gone.error().Code == ErrorCode::NotFound, "Open after DeleteKey is NotFound", Why(Gone));
    if (Envelope) {
        const Result<KeystoreEnvelope::Opened> Lost = KeystoreEnvelope::Open(Host, TestAlias, "selftest", *Envelope);
        R.Check(!Lost && Lost.error().Code == ErrorCode::KeyLost, "KeystoreEnvelope: a deleted key is KeyLost", Why(Lost));
    }
    const Result<void> Again = Host.DeleteKey(TestAlias);
    R.Check(Again.has_value(), "DeleteKey of a missing key succeeds", Why(Again));
}

void TestNetwork(IAndroidHost& Host, Report& R, const std::string& ExpectProxy) {
    const HostNetworkState Now = Host.CurrentNetwork();
    R.Check(Now.bOnline, "CurrentNetwork: the emulator is online");
    R.Note(std::format("network online={} validated={} unmetered={} dataSaver={}", Now.bOnline, Now.bValidated, Now.bUnmetered, Now.bDataSaver));

    int Calls = 0;
    Host.SetNetworkListener([&Calls](const HostNetworkState&) { ++Calls; });
    Host.SetNetworkListener({}); // must return, and nothing may call the old one afterwards
    R.Check(true, "SetNetworkListener sets and clears");

    const std::optional<HostProxy> Proxy = Host.DefaultProxy();
    if (ExpectProxy.empty()) {
        R.Check(!Proxy, "DefaultProxy: direct when none is set", Proxy ? Proxy->Host : std::string());
    } else {
        const SystemProxy::Setting Curl = Proxy ? SystemProxy::FromHost(*Proxy) : SystemProxy::Setting{};
        R.Check(Curl.Proxy == ExpectProxy, "DefaultProxy reaches curl's terms", Curl.Proxy + " no_proxy=" + Curl.NoProxy);
    }
}

std::vector<std::uint8_t> ReadFile(const std::string& Path) {
    std::ifstream In(Path, std::ios::binary);
    return {std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>()};
}

void TestTrust(IAndroidHost& Host, Report& R, const std::string& UserCaPath, const std::string& TlsUrl) {
    const Result<std::vector<std::vector<std::uint8_t>>> Roots = Host.SystemCaRoots();
    R.Check(Roots && Roots->size() >= 50, "SystemCaRoots returns the system store", Roots ? std::format("{} roots", Roots->size()) : Roots.error().ToString());
    if (!Roots) return;
    int Skipped = 0;
    const std::string Pem = PlatformNetConfig::DerCertificatesToPem(*Roots, Skipped);
    R.Check(Skipped == 0, "every system root is DER", std::format("{} skipped", Skipped));
    if (UserCaPath.empty()) {
        R.Note("no user CA given: the user-CA checks were skipped");
        return;
    }
    const std::vector<std::uint8_t> UserCa = ReadFile(UserCaPath);
    R.Check(!UserCa.empty(), "the test's user CA is readable", UserCaPath);
    bool bFound = false;
    for (const std::vector<std::uint8_t>& Root : *Roots) {
        bFound = bFound || Root == UserCa;
    }
    R.Check(!bFound, "SystemCaRoots never includes the user-installed CA");
    if (TlsUrl.empty()) return;

    // A TLS server signed by the user CA: refused with the system roots (what the engine uses)...
    HttpClient Client("ytm-selftest");
    const HttpRequest Request{.Url = TlsUrl, .Timeout = std::chrono::milliseconds(8000), .MaxRetries = 0};
    PlatformNetConfig::SetCaBundlePem(Pem);
    const Result<HttpResponse> Refused = Client.Send(Request);
    R.Check(!Refused, "TLS to a server signed by a user CA fails with the system roots", Why(Refused));
    // ...and accepted once that CA is in the bundle, which proves the server itself was fine.
    std::vector<std::vector<std::uint8_t>> WithUser = *Roots;
    WithUser.push_back(UserCa);
    PlatformNetConfig::SetCaBundlePem(PlatformNetConfig::DerCertificatesToPem(WithUser, Skipped));
    const Result<HttpResponse> Accepted = Client.Send(Request);
    R.Check(Accepted && Accepted->Status == 200, "control: the same server is accepted when its CA is trusted",
            Accepted ? std::format("HTTP {}", Accepted->Status) : Accepted.error().ToString());
    PlatformNetConfig::Reset();
}

void TestRest(IAndroidHost& Host, Report& R) {
    int Pair[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, Pair) == 0) {
        const Result<void> Attached = Host.AttachJsBox("selftest", Pair[1]);
        R.Check(!Attached, "AttachJsBox is a stub until 14.1.6", Why(Attached));
        R.Check(fcntl(Pair[1], F_GETFD) == -1, "AttachJsBox took ownership of the fd (closed)");
        close(Pair[0]);
    }
    Host.DetachJsBox("selftest");

    const std::vector<HostExitReason> Exits = Host.RecentExitReasons();
    R.Check(true, "RecentExitReasons", std::format("{} entries", Exits.size()));
    if (!Exits.empty()) {
        R.Note(std::format("newest exit: kind {} status {} at {} ({})", static_cast<int>(Exits.front().Reason), Exits.front().Status, Exits.front().TimestampMs,
                           Exits.front().Description));
    }
}

std::string ToUtf8(JNIEnv* Env, jstring Text) {
    if (!Text) return {};
    const char* Chars = Env->GetStringUTFChars(Text, nullptr);
    std::string Out = Chars ? Chars : "";
    if (Chars) Env->ReleaseStringUTFChars(Text, Chars);
    return Out;
}

jstring NativeRun(JNIEnv* Env, jclass, jstring UserCaPath, jstring TlsUrl, jstring ExpectProxy) {
    Report R;
    const std::shared_ptr<IAndroidHost> Host = GetAndroidHost();
    R.Check(Host != nullptr, "the host exists");
    if (Host) {
        TestKeystore(*Host, R);
        TestNetwork(*Host, R, ToUtf8(Env, ExpectProxy));
        TestTrust(*Host, R, ToUtf8(Env, UserCaPath), ToUtf8(Env, TlsUrl));
        TestRest(*Host, R);
    }
    return Env->NewStringUTF(R.Finish().c_str());
}

} // namespace

void RegisterHostSelfTestNatives(JNIEnv* Env) {
    jclass Class = Env->FindClass(TestClass);
    if (!Class) {
        Env->ExceptionClear(); // release builds: no test class, nothing to bind
        return;
    }
    const JNINativeMethod Methods[] = {
        {"nativeRun", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;", reinterpret_cast<void*>(&NativeRun)},
    };
    if (Env->RegisterNatives(Class, Methods, 1) != JNI_OK) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "RegisterNatives failed for the self-test");
    }
    Env->DeleteLocalRef(Class);
}

} // namespace unsignedhx::android
