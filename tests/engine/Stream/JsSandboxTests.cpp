#include <gtest/gtest.h>

#include <windows.h>

#include <fstream>
#include <nlohmann/json.hpp>

#include "engine/Public/Stream/JsSandbox.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;
using namespace std::chrono_literals;

namespace {
    std::filesystem::path BoxPath() {
        // Tests run from build/<preset>/tests; the box is built into build/<preset>/jsbox.
        auto Here = JsSandbox::DefaultExePath().parent_path();
        return Here.parent_path() / "jsbox" / "ytm-jsbox.exe";
    }
} // namespace

TEST(JsSandbox, LoadsAndCallsFunctions) {
    JsSandbox Box(BoxPath());
    ASSERT_TRUE(Box.Load("function swap(a){var b=a.split('');var c=b[0];b[0]=b[2];b[2]=c;return b.join('')}"));
    auto R = Box.Call("swap", {"abcdef"});
    ASSERT_TRUE(R) << R.error().ToString();
    EXPECT_EQ(*R, "cbadef");
}

TEST(JsSandbox, HasNoHostAccess) {
    JsSandbox Box(BoxPath());
    ASSERT_TRUE(Box.Load("function probe(){return [typeof std, typeof os, typeof require, typeof fetch, typeof XMLHttpRequest, typeof process].join(',')}"));
    EXPECT_EQ(*Box.Call("probe", {}), "undefined,undefined,undefined,undefined,undefined,undefined");
}

TEST(JsSandbox, InfiniteLoopIsInterruptedAndBoxStaysUsable) {
    JsSandbox Box(BoxPath());
    ASSERT_TRUE(Box.Load("function spin(){ while(true){} }"));
    const auto Start = std::chrono::steady_clock::now();
    EXPECT_FALSE(Box.Call("spin", {}, 300ms));
    EXPECT_LT(std::chrono::steady_clock::now() - Start, 3s);
    ASSERT_TRUE(Box.Load("function ok(){return 'alive'}"));
    EXPECT_EQ(*Box.Call("ok", {}), "alive");
}

TEST(JsSandbox, MemoryBombHitsTheCapAndBoxRecovers) {
    JsSandbox Box(BoxPath());
    ASSERT_TRUE(Box.Load("function bomb(){var a=[];while(true){a.push(new Array(1e6).fill(7))}}"));
    EXPECT_FALSE(Box.Call("bomb", {}, 10'000ms));
    // Whether the JS heap cap or the job's process cap fired, the next call must work.
    ASSERT_TRUE(Box.Load("function ok(){return 'recovered'}"));
    EXPECT_EQ(*Box.Call("ok", {}), "recovered");
}

TEST(JsSandbox, ChildReallyRunsAtLowIntegrityInsideTheJob) {
    JsSandbox Box(BoxPath());
    auto Rid = Box.GetChildIntegrityRid();
    ASSERT_TRUE(Rid) << Rid.error().ToString();
    EXPECT_EQ(*Rid, 0x1000u) << "SECURITY_MANDATORY_LOW_RID";
    auto InJob = Box.IsChildInJob();
    ASSERT_TRUE(InJob);
    EXPECT_TRUE(*InJob);
}

// M6 security pass: low integrity alone still allows reading the user's files, DPAPI and
// sockets. The box must be an AppContainer with no capabilities, unable to spawn processes,
// loading Microsoft-signed DLLs only. Checked on the real child, not assumed.
TEST(JsSandbox, ChildIsACapabilitylessAppContainerWithMitigations) {
    JsSandbox Box(BoxPath());
    auto State = Box.Inspect();
    ASSERT_TRUE(State) << State.error().ToString();
    EXPECT_TRUE(State->bAppContainer);
    EXPECT_EQ(State->CapabilityCount, 0u) << "no internetClient, no library/profile capability";
    EXPECT_TRUE(State->bChildProcessesBlocked);
    EXPECT_TRUE(State->bMicrosoftSignedOnly);
    // ADR-0238: the job limits are read back from the kernel, not assumed (the calls that set
    // them were unchecked, so a failed one started the box without that limit).
    constexpr std::uint32_t Wanted = JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
                                     JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION | JOB_OBJECT_LIMIT_PROCESS_TIME;
    EXPECT_EQ(State->JobLimitFlags & Wanted, Wanted);
    EXPECT_EQ(State->JobProcessMemoryLimit, 512ull * 1024 * 1024);
    EXPECT_EQ(State->JobActiveProcessLimit, 1u);
    EXPECT_EQ(State->JobUiRestrictions & (JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_READCLIPBOARD | JOB_OBJECT_UILIMIT_WRITECLIPBOARD |
                                          JOB_OBJECT_UILIMIT_GLOBALATOMS | JOB_OBJECT_UILIMIT_HANDLES),
              static_cast<std::uint32_t>(JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_READCLIPBOARD | JOB_OBJECT_UILIMIT_WRITECLIPBOARD |
                                         JOB_OBJECT_UILIMIT_GLOBALATOMS | JOB_OBJECT_UILIMIT_HANDLES));
    // And it still works.
    ASSERT_TRUE(Box.Load("function twice(s){return s+s}"));
    EXPECT_EQ(*Box.Call("twice", {"ab"}), "abab");
}

namespace {
    /** Runs the box directly (no sandbox: a protocol test) with Input on stdin; its stdout lines. */
    std::vector<std::string> RunBoxRaw(const std::string& Input) {
        const auto Dir = Testing::TestTempDir("ytm-jsbox-raw-" + std::to_string(GetCurrentProcessId()));
        std::filesystem::create_directories(Dir);
        std::ofstream(Dir / "in.txt", std::ios::binary) << Input;
        SECURITY_ATTRIBUTES Inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        const HANDLE In = CreateFileW((Dir / "in.txt").c_str(), GENERIC_READ, FILE_SHARE_READ, &Inherit, OPEN_EXISTING, 0, nullptr);
        const HANDLE Out = CreateFileW((Dir / "out.txt").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &Inherit, CREATE_ALWAYS, 0, nullptr);
        STARTUPINFOW Startup{};
        Startup.cb = sizeof(Startup);
        Startup.dwFlags = STARTF_USESTDHANDLES;
        Startup.hStdInput = In;
        Startup.hStdOutput = Out;
        Startup.hStdError = Out;
        PROCESS_INFORMATION Info{};
        std::wstring Command = L"\"" + BoxPath().wstring() + L"\"";
        const BOOL bStarted = CreateProcessW(BoxPath().c_str(), Command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &Startup, &Info);
        if (bStarted) {
            WaitForSingleObject(Info.hProcess, 30'000);
            CloseHandle(Info.hThread);
            CloseHandle(Info.hProcess);
        }
        CloseHandle(In);
        CloseHandle(Out);
        std::vector<std::string> Lines;
        std::ifstream Reader(Dir / "out.txt", std::ios::binary);
        for (std::string Line; std::getline(Reader, Line);) {
            Lines.push_back(Line);
        }
        Reader.close();
        std::error_code Ec;
        std::filesystem::remove_all(Dir, Ec);
        return Lines;
    }
} // namespace

// ADR-0238: json::value() threw type_error on a wrong-typed field and main() had no catch, so one
// such request ended the box. Every request gets a reply and the box keeps going.
TEST(JsSandbox, WrongTypedRequestFieldsGetRepliesNotACrash) {
    const std::vector<std::string> Lines = RunBoxRaw(
        "{\"id\":\"seven\",\"op\":\"load\",\"source\":\"function f(){return 'ok'}\"}\n"
        "{\"id\":2,\"op\":5}\n"
        "{\"id\":3,\"op\":\"load\",\"source\":[1],\"timeout_ms\":\"soon\"}\n"
        "{\"id\":4,\"op\":\"call\",\"fn\":{\"x\":1},\"timeout_ms\":-5}\n"
        "{\"id\":5,\"op\":\"call\",\"fn\":\"f\",\"args\":[],\"timeout_ms\":1e9}\n");
    ASSERT_EQ(Lines.size(), 5u) << "one reply per request; the box survived all of them";
    const nlohmann::json First = nlohmann::json::parse(Lines[0]);
    EXPECT_EQ(First["id"], 0) << "a non-integer id echoes as 0";
    EXPECT_EQ(First["ok"], true);
    EXPECT_EQ(nlohmann::json::parse(Lines[1])["error"], "unknown op");
    EXPECT_EQ(nlohmann::json::parse(Lines[2])["ok"], true) << "an empty source evaluates";
    EXPECT_EQ(nlohmann::json::parse(Lines[3])["ok"], false);
    const nlohmann::json Last = nlohmann::json::parse(Lines[4]);
    EXPECT_EQ(Last["id"], 5);
    EXPECT_EQ(Last["result"], "ok") << "a float timeout falls back to the default";
}

// ADR-0238: JS_ToCString writes a lone surrogate as invalid UTF-8 and dump() threw on it, ending
// the box (the host saw "jsbox exited"). It is replaced with U+FFFD instead.
TEST(JsSandbox, ALoneSurrogateInAResultIsReplacedNotFatal) {
    JsSandbox Box(BoxPath());
    ASSERT_TRUE(Box.Load("function lone(){return 'a\\uD800b'} function boom(){throw 'x\\uDFFF'}"));
    const auto R = Box.Call("lone", {});
    ASSERT_TRUE(R) << R.error().ToString();
    EXPECT_TRUE(R->starts_with("a\xEF\xBF\xBD")) << *R; // U+FFFD for the bytes of the lone surrogate
    EXPECT_TRUE(R->ends_with("b")) << *R;
    const auto Thrown = Box.Call("boom", {});
    ASSERT_FALSE(Thrown);
    EXPECT_EQ(Thrown.error().Code, ErrorCode::ParseError) << "a JS error reply, not a dead box";
}

// 14.1.6: a wedge QuickJS's interrupt can't end (a debug box's "stall" op). The host gives up at
// its own deadline, kills the box, and the next call gets a fresh one without the old code.
TEST(JsSandbox, HostTimeoutKillsAWedgedBoxAndTheNextCallRespawns) {
#ifdef NDEBUG
    GTEST_SKIP() << "release boxes have no stall op";
#endif
    JsSandbox Box(BoxPath());
    ASSERT_TRUE(Box.Load("function ok(){return 'fresh'}"));
    const auto Start = std::chrono::steady_clock::now();
    const auto Stalled = Box.StallForTest(30s, 200ms);
    ASSERT_FALSE(Stalled);
    EXPECT_EQ(Stalled.error().Code, ErrorCode::Timeout);
    EXPECT_LT(std::chrono::steady_clock::now() - Start, 5s);
    EXPECT_FALSE(Box.Call("ok", {})) << "a new box has none of the old one's code";
    ASSERT_TRUE(Box.Load("function ok(){return 'fresh'}"));
    EXPECT_EQ(*Box.Call("ok", {}), "fresh");
}

TEST(JsSandbox, ResetDropsLoadedCodeAndMissingBoxIsAnError) {
    JsSandbox Box(BoxPath());
    ASSERT_TRUE(Box.Load("function f(){return 1}"));
    ASSERT_TRUE(Box.Reset());
    EXPECT_FALSE(Box.Call("f", {}));
    JsSandbox Missing("C:\\definitely\\not\\here\\ytm-jsbox.exe");
    EXPECT_EQ(Missing.Load("1").error().Code, ErrorCode::NotFound);
}
