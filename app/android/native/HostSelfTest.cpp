// The AndroidHost self-test (ROADMAP 14.2.2, 14.1.3 and the JS sandbox of 14.1.6), run on an emulator by the debug-only
// instrumentation com.unsignedhub.unrecorded.selftest.HostSelfTest through
// tools/android/host-selftest.ps1. Every IAndroidHost method is driven end to end: C++ -> JNI ->
// Kotlin -> Android services. Its natives are bound only when that class is in the APK (debug
// builds), so release builds carry this code but nothing can call it.
//
// No secret is real: the test seals fixed strings under its own key alias.

#include <android/log.h>
#include <fcntl.h>
#include <jni.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/android/native/AndroidHost.h"
#include "engine/Public/Core/Paths.h"
#include "engine/Public/Crypto/KeystoreEnvelope.h"
#include "engine/Public/Stream/CipherSolver.h"
#include "engine/Public/Stream/JsSandbox.h"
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

/** True once the process is gone (kill(pid, 0) says ESRCH; EPERM means it still exists, as another UID). */
bool WaitGone(const std::int32_t Pid, const std::chrono::milliseconds Within) {
    const auto Until = std::chrono::steady_clock::now() + Within;
    while (std::chrono::steady_clock::now() < Until) {
        if (Pid > 0 && kill(Pid, 0) != 0 && errno == ESRCH) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

long long MsSince(const std::chrono::steady_clock::time_point Start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - Start).count();
}

/** Inspect() of a fresh box: the isolation claims of ADR-0255 / ADR-0337, measured inside it. */
std::int32_t CheckIsolation(JsSandbox& Box, Report& R, const char* Label) {
    const Result<JsSandbox::Isolation> I = Box.Inspect();
    R.Check(I.has_value(), std::format("{}: Inspect answers", Label), Why(I));
    if (!I) return 0;
    const std::uint32_t AppId = I->Uid % 100000;
    R.Check(AppId >= 90000 && AppId <= 99999, std::format("{}: the box runs as an isolated UID", Label), std::format("uid {}", I->Uid));
    R.Check(I->Uid != getuid(), std::format("{}: not the app's UID", Label), std::format("app {}", getuid()));
    R.Check(I->Pid > 0 && I->Pid != getpid(), std::format("{}: its own process", Label), std::format("pid {}", I->Pid));
    R.Check(I->SeccompMode == 2, std::format("{}: seccomp mode 2 in /proc/self/status", Label), std::format("Seccomp: {}", I->SeccompMode));
    R.Check(I->bOwnSeccompFilter, std::format("{}: the box installed its own seccomp baseline", Label));
    R.Check(I->bNoNewPrivs, std::format("{}: NoNewPrivs is set", Label));
    R.Check(I->UnixSocketErrno == EPERM, std::format("{}: socket(AF_UNIX) fails with EPERM (our filter)", Label), std::format("errno {}", I->UnixSocketErrno));
    R.Check(I->InetSocketErrno != 0, std::format("{}: socket(AF_INET) fails", Label), std::format("errno {}", I->InetSocketErrno));
    R.Check(I->AppDataErrno > 0, std::format("{}: the app's data folder can't be opened", Label), std::format("errno {}", I->AppDataErrno));
    R.Note(std::format("{}: uid {} pid {} Seccomp {} Seccomp_filters {}", Label, I->Uid, I->Pid, I->SeccompMode, I->SeccompFilters));
    return I->Pid;
}

/** The box itself: limits, deadline, watchdog, rebind, idle unbind (ROADMAP 14.1.6). */
void TestJsBoxService(const std::shared_ptr<IAndroidHost>& Host, Report& R) {
    using namespace std::chrono_literals;
    JsSandbox Box(JsSandbox::DefaultExePath());
    const Result<void> NoHost = Box.Load("1");
    R.Check(!NoHost && NoHost.error().Code == ErrorCode::InvalidState, "JsSandbox without a host fails closed", Why(NoHost));
    Box.SetPlatformHost(Host);

    const std::int32_t FirstPid = CheckIsolation(Box, R, "fresh box");
    if (FirstPid == 0) return; // no box: every check below would fail for the same reason

    R.Check(Box.Load("function swap(a){var b=a.split('');var c=b[0];b[0]=b[2];b[2]=c;return b.join('')}").has_value(), "Load");
    const Result<std::string> Swapped = Box.Call("swap", {"abcdef"});
    R.Check(Swapped && *Swapped == "cbadef", "Call returns the function's result", Swapped ? *Swapped : Why(Swapped));

    (void)Box.Load("function probe(){return [typeof std, typeof os, typeof require, typeof fetch, typeof XMLHttpRequest, typeof process].join(',')}");
    const Result<std::string> Probe = Box.Call("probe", {});
    R.Check(Probe && *Probe == "undefined,undefined,undefined,undefined,undefined,undefined", "no host APIs in the JS context", Probe ? *Probe : Why(Probe));

    (void)Box.Load("function spin(){ while(true){} }");
    auto Start = std::chrono::steady_clock::now();
    const Result<std::string> Spun = Box.Call("spin", {}, 300ms);
    R.Check(!Spun && Spun.error().Code == ErrorCode::ParseError && MsSince(Start) < 3000, "an infinite loop is interrupted at its deadline", std::format("{} ms, {}", MsSince(Start), Why(Spun)));
    (void)Box.Load("function ok(){return 'alive'}");
    const Result<std::string> Alive = Box.Call("ok", {});
    R.Check(Alive && *Alive == "alive", "the box stays usable after the interrupt", Why(Alive));

    (void)Box.Load("function bomb(){var a=[];while(true){a.push(new Array(1e6).fill(7))}}");
    // Generous deadline: filling 256 MB takes about 1 s on a quiet emulator but several on a loaded host.
    // A cap that didn't hold would still fail here (Timeout or IoError, not ParseError).
    Start = std::chrono::steady_clock::now();
    const Result<std::string> Bomb = Box.Call("bomb", {}, 30'000ms);
    R.Check(!Bomb && Bomb.error().Code == ErrorCode::ParseError, "a memory bomb hits the 256 MB heap cap (a JS error, the box lives)", std::format("{} ms, {}", MsSince(Start), Why(Bomb)));
    (void)Box.Load("function ok(){return 'recovered'}");
    const Result<std::string> Recovered = Box.Call("ok", {});
    R.Check(Recovered && *Recovered == "recovered", "the box recovers after the memory bomb", Why(Recovered));

    (void)Box.Load("function lone(){return 'a\\uD800b'}");
    const Result<std::string> Lone = Box.Call("lone", {});
    R.Check(Lone && Lone->starts_with("a\xEF\xBF\xBD") && Lone->ends_with("b"), "a lone surrogate comes back as U+FFFD", Why(Lone));

    (void)Box.Load("function f(){return 1}");
    R.Check(Box.Reset().has_value() && !Box.Call("f", {}), "Reset drops the loaded code");

    // A wedge the interrupt can't end: the host gives up at its deadline and unbinds; the next
    // call binds a new process, and the old one is gone (its watchdog or the closed socket).
    Start = std::chrono::steady_clock::now();
    const Result<void> Stalled = Box.StallForTest(30s, 300ms);
    R.Check(!Stalled && Stalled.error().Code == ErrorCode::Timeout && MsSince(Start) < 3000, "a wedged box times out at the host",
            std::format("{} ms, {}", MsSince(Start), Why(Stalled)));
    R.Check(Box.CurrentBox() == 0, "the wedged box is unbound");
    const std::int32_t SecondPid = CheckIsolation(Box, R, "rebound box");
    R.Check(SecondPid > 0 && SecondPid != FirstPid, "a rebind after an overrun is a new process", std::format("{} -> {}", FirstPid, SecondPid));
    R.Check(WaitGone(FirstPid, 5s), "the overrun box's process ended", std::format("pid {}", FirstPid));

    // Idle unbind (60 s in the app; 1.5 s here).
    Box.SetIdleTimeout(1500ms);
    std::this_thread::sleep_for(3s);
    R.Check(Box.CurrentBox() == 0, "an idle box is unbound");
    R.Check(WaitGone(SecondPid, 5s), "the idle box's process ended", std::format("pid {}", SecondPid));
    const Result<JsSandbox::Isolation> Third = Box.Inspect();
    R.Check(Third && Third->Pid != SecondPid, "the next call after an idle unbind binds a new process", Why(Third));
}

/** The box's own watchdog, without the host's deadline: a raw client that never gives up. */
void TestJsBoxWatchdog(IAndroidHost& Host, Report& R) {
    int Pair[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, Pair) != 0) {
        R.Check(false, "socketpair for the raw jsbox client");
        return;
    }
    const Result<void> Attached = Host.AttachJsBox("selftest_watchdog", Pair[1]);
    R.Check(Attached.has_value(), "AttachJsBox binds a raw box", Why(Attached));
    R.Check(fcntl(Pair[1], F_GETFD) == -1, "AttachJsBox took ownership of the fd (closed here)");
    if (Attached) {
        const std::string Line = R"({"id":1,"op":"stall","ms":30000,"timeout_ms":200})" "\n";
        (void)send(Pair[0], Line.data(), Line.size(), MSG_NOSIGNAL);
        timeval Wait{.tv_sec = 6, .tv_usec = 0};
        setsockopt(Pair[0], SOL_SOCKET, SO_RCVTIMEO, &Wait, sizeof(Wait));
        const auto Start = std::chrono::steady_clock::now();
        char Byte = 0;
        const ssize_t Got = recv(Pair[0], &Byte, 1, 0);
        R.Check(Got == 0 && MsSince(Start) < 5000, "the box's watchdog ends a wedged process (socket closes)",
                std::format("recv {} after {} ms", Got, MsSince(Start)));
    }
    close(Pair[0]);
    Host.DetachJsBox("selftest_watchdog");
    Host.DetachJsBox("selftest_watchdog"); // twice, and an unknown name: no-ops
    Host.DetachJsBox("selftest_never_bound");

    // The host owns the fd even when it refuses: an empty instance name.
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, Pair) == 0) {
        const Result<void> Refused = Host.AttachJsBox("", Pair[1]);
        R.Check(!Refused, "AttachJsBox refuses an empty instance name", Why(Refused));
        R.Check(fcntl(Pair[1], F_GETFD) == -1, "a refused AttachJsBox still closes the fd");
        close(Pair[0]);
    }
}

std::string ReadText(const std::string& Path) {
    std::ifstream In(Path, std::ios::binary);
    return {std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>()};
}

/** The engine's player-JS path through the real Android sandbox: recorded fixtures only, no network. */
void TestCipherSolver(const std::shared_ptr<IAndroidHost>& Host, Report& R, const std::string& PlayerJs, const std::string& PairsPath) {
    using namespace std::chrono_literals;
    const std::filesystem::path SolverDir = CipherSolver::DefaultSolverDir();
    std::error_code Ec;
    R.Check(std::filesystem::exists(SolverDir / "lib.min.js", Ec) && std::filesystem::exists(SolverDir / "core.min.js", Ec),
            "the solver was installed from the APK assets", SolverDir.string());

    JsSandbox Box(JsSandbox::DefaultExePath());
    Box.SetPlatformHost(Host);
    {
        // A tampered solver never reaches the box.
        const std::filesystem::path Tampered = Paths::GetCacheDir() / "selftest-ejs-tampered";
        std::filesystem::create_directories(Tampered, Ec);
        std::filesystem::copy_file(SolverDir / "lib.min.js", Tampered / "lib.min.js", std::filesystem::copy_options::overwrite_existing, Ec);
        std::ofstream(Tampered / "core.min.js") << "var jsc = function(){ /* evil */ };";
        CipherSolver Solver(Box, Tampered);
        const Result<void> Refused = Solver.PreparePlayer("b485e332", "var x = 1;");
        R.Check(!Refused && Refused.error().Code == ErrorCode::CryptoError, "a tampered solver file is refused", Why(Refused));
        std::filesystem::remove_all(Tampered, Ec);
    }
    if (PlayerJs.empty() || PairsPath.empty()) {
        R.Note("no player fixture given: the signature/n-param checks were skipped");
        return;
    }
    const std::string Js = ReadText(PlayerJs);
    const nlohmann::json Pairs = nlohmann::json::parse(ReadText(PairsPath), nullptr, false);
    R.Check(!Js.empty() && Pairs.is_object() && Pairs.contains("sig") && Pairs.contains("n"), "the player fixture is readable", PlayerJs);
    if (Js.empty() || !Pairs.is_object() || !Pairs.contains("sig") || !Pairs.contains("n")) return;
    const std::string PlayerId = Pairs.value("player", std::string("fixture"));
    std::vector<std::string> Sig, N;
    for (const auto& [In, Out] : Pairs["sig"].items()) Sig.push_back(In);
    for (const auto& [In, Out] : Pairs["n"].items()) N.push_back(In);

    const std::filesystem::path Cache = Paths::GetCacheDir() / "selftest-player";
    std::filesystem::remove_all(Cache, Ec);
    CipherSolver Solver(Box, SolverDir, Cache);
    const auto Start = std::chrono::steady_clock::now();
    const Result<void> Prepared = Solver.PreparePlayer(PlayerId, Js);
    R.Check(Prepared.has_value(), "the recorded player preprocesses in the box", std::format("{} ms, {}", MsSince(Start), Why(Prepared)));
    if (!Prepared) return;
    const auto Matches = [&](const CipherSolver::Solutions& S) {
        bool bAll = S.Sig.size() == Sig.size() && S.N.size() == N.size();
        for (const auto& [In, Out] : Pairs["sig"].items()) bAll = bAll && S.Sig.contains(In) && S.Sig.at(In) == Out.get<std::string>();
        for (const auto& [In, Out] : Pairs["n"].items()) bAll = bAll && S.N.contains(In) && S.N.at(In) == Out.get<std::string>();
        return bAll;
    };
    const Result<CipherSolver::Solutions> Solved = Solver.Solve(Sig, N);
    R.Check(Solved && Matches(*Solved), "signature and n-param solve to the recorded outputs",
            Solved ? std::format("{} sig + {} n", Solved->Sig.size(), Solved->N.size()) : Why(Solved));

    // After the box is replaced (an overrun here; the idle unbind in the app) Solve re-adopts the cached player.
    (void)Box.StallForTest(30s, 200ms);
    const Result<CipherSolver::Solutions> Again = Solver.Solve(Sig, N);
    R.Check(Again && Matches(*Again), "Solve after the box was replaced (cached player re-adopted)", Why(Again));

    // Player code shares the context with our glue: hostile replies are errors, never a crash.
    bool bAllErrors = true;
    for (const char* Hostile : {"ytmSolve = function(){ return '[1,2,3]' }", "ytmSolve = function(){ return JSON.stringify({responses: [1]}) }",
                                "ytmSolve = function(){ return JSON.stringify({responses: [{type: 'result', data: {abc: 7}}]}) }"}) {
        if (!Solver.PreparePlayer(PlayerId, Js) || !Box.Load(Hostile)) {
            bAllErrors = false;
            continue;
        }
        const Result<CipherSolver::Solutions> Bad = Solver.Solve({}, {"abc"});
        bAllErrors = bAllErrors && !Bad && Bad.error().Code == ErrorCode::ParseError;
    }
    R.Check(bAllErrors && !Solver.IsPrepared(PlayerId), "hostile solver replies are ParseErrors and drop the player");
    std::filesystem::remove_all(Cache, Ec);
}

void TestRest(IAndroidHost& Host, Report& R) {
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

jstring NativeRun(JNIEnv* Env, jclass, jstring UserCaPath, jstring TlsUrl, jstring ExpectProxy, jstring PlayerJs, jstring PlayerPairs) {
    Report R;
    const std::shared_ptr<IAndroidHost> Host = GetAndroidHost();
    R.Check(Host != nullptr, "the host exists");
    if (Host) {
        TestKeystore(*Host, R);
        TestNetwork(*Host, R, ToUtf8(Env, ExpectProxy));
        TestTrust(*Host, R, ToUtf8(Env, UserCaPath), ToUtf8(Env, TlsUrl));
        TestJsBoxService(Host, R);
        TestJsBoxWatchdog(*Host, R);
        TestCipherSolver(Host, R, ToUtf8(Env, PlayerJs), ToUtf8(Env, PlayerPairs));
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
        {"nativeRun", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;",
         reinterpret_cast<void*>(&NativeRun)},
    };
    if (Env->RegisterNatives(Class, Methods, 1) != JNI_OK) {
        Env->ExceptionClear();
        __android_log_print(ANDROID_LOG_ERROR, Tag, "RegisterNatives failed for the self-test");
    }
    Env->DeleteLocalRef(Class);
}

} // namespace unsignedhx::android
