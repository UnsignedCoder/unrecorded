#include <gtest/gtest.h>

#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <exception>
#include <format>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "engine/Public/Core/CrashReporter.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <crtdbg.h>
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;

namespace {
    /** Environment variables that turn the CrashChild test into the crashing child. */
    constexpr const wchar_t* ModeVariable = L"YTM_CRASH_TEST_MODE";
    constexpr const wchar_t* DirVariable = L"YTM_CRASH_TEST_DIR";

    /** Reads an environment variable ("" if unset). */
    std::wstring Env(const wchar_t* Name) {
        wchar_t Buffer[1024];
        const DWORD Length = GetEnvironmentVariableW(Name, Buffer, 1024);
        return Length > 0 && Length < 1024 ? std::wstring(Buffer, Length) : std::wstring();
    }

    /** Never inlined, so it shows up as its own frame in the report. */
    __declspec(noinline) void WriteThroughNull() {
        volatile int* Pointer = nullptr;
        *Pointer = 42;
    }

    /**
     * Re-runs this test executable as a child that installs the reporter and crashes in the
     * given way, then returns the report it wrote ("" if none).
     */
    std::string CrashChildAndReadReport(const std::wstring& Mode, DWORD& OutExitCode) {
        const std::filesystem::path Dir = Testing::TestTempDir("ytm-crash-test") / (L"ytm-crash-test-" + Mode + L"-" + std::to_wstring(GetCurrentProcessId()));
        std::error_code Ec;
        std::filesystem::remove_all(Dir, Ec);
        std::filesystem::create_directories(Dir, Ec);

        wchar_t Self[MAX_PATH];
        GetModuleFileNameW(nullptr, Self, MAX_PATH);
        // No gtest SEH catching in the child: the exception must reach the unhandled filter.
        std::wstring CommandLine = L"\"" + std::wstring(Self) + L"\" --gtest_filter=CrashReporter.CrashChild --gtest_catch_exceptions=0";
        SetEnvironmentVariableW(ModeVariable, Mode.c_str());
        SetEnvironmentVariableW(DirVariable, Dir.wstring().c_str());
        // Inherited by the child: no "stopped working" or CRT dialog on the desktop.
        const UINT OldMode = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
        STARTUPINFOW Startup{sizeof(STARTUPINFOW)};
        PROCESS_INFORMATION Process{};
        const BOOL bStarted = CreateProcessW(Self, CommandLine.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &Startup, &Process);
        SetErrorMode(OldMode);
        SetEnvironmentVariableW(ModeVariable, nullptr);
        SetEnvironmentVariableW(DirVariable, nullptr);
        if (!bStarted) {
            return {};
        }
        if (WaitForSingleObject(Process.hProcess, 60'000) != WAIT_OBJECT_0) {
            TerminateProcess(Process.hProcess, 1);
        }
        GetExitCodeProcess(Process.hProcess, &OutExitCode);
        CloseHandle(Process.hThread);
        CloseHandle(Process.hProcess);

        std::string Report;
        for (const auto& Entry : std::filesystem::directory_iterator(Dir, Ec)) {
            if (Entry.path().filename().wstring().starts_with(L"crash-") && Entry.path().extension() == L".txt") {
                std::ifstream In(Entry.path(), std::ios::binary);
                std::stringstream Text;
                Text << In.rdbuf();
                Report = Text.str();
            }
        }
        std::filesystem::remove_all(Dir, Ec);
        return Report;
    }
} // namespace

// The crashing half. Skipped in a normal run; CrashChildAndReadReport starts it with the
// environment variables set. This is the "hidden crash command": it exists only in the test
// executable, never in the app.
TEST(CrashReporter, CrashChild) {
    const std::wstring Mode = Env(ModeVariable);
    if (Mode.empty()) {
        GTEST_SKIP() << "only runs as the child of WritesAReportForEachKindOfCrash";
    }
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_DEBUG);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_DEBUG);
    CrashReporter::Install(Env(DirVariable));
    if (Mode == L"access") {
        WriteThroughNull();
    } else if (Mode == L"abort") {
        std::abort();
    } else if (Mode == L"terminate") {
        std::terminate();
    } else if (Mode == L"invalid") {
        // A buffer too small for strcpy_s is an invalid parameter to the CRT.
        char Tiny[2];
        const char* volatile Source = "too long";
        strcpy_s(Tiny, sizeof(Tiny), Source);
    }
    FAIL() << "should have crashed";
}

TEST(CrashReporter, WritesAReportForEachKindOfCrash) {
    struct Case {
        const wchar_t* Mode;
        unsigned long Code;
    };
    for (const Case& Kind : {Case{L"access", EXCEPTION_ACCESS_VIOLATION}, Case{L"abort", CrashReporter::AbortCode},
                             Case{L"terminate", CrashReporter::AbortCode}, Case{L"invalid", CrashReporter::InvalidParameterCode}}) {
        std::string ModeName;
        for (const wchar_t* Character = Kind.Mode; *Character; ++Character) {
            ModeName += static_cast<char>(*Character); // ASCII mode names
        }
        SCOPED_TRACE(ModeName);
        DWORD ExitCode = 0;
        const std::string Report = CrashChildAndReadReport(Kind.Mode, ExitCode);
        EXPECT_NE(ExitCode, 0u) << "the child must not survive";
        ASSERT_FALSE(Report.empty()) << "no crash-*.txt was written";
        EXPECT_NE(Report.find(std::format("exception 0x{:08x}", Kind.Code)), std::string::npos) << Report;
        EXPECT_NE(Report.find(std::string(CrashReporter::DescribeCode(Kind.Code))), std::string::npos);
        EXPECT_NE(Report.find("#00 "), std::string::npos) << "no stack frames: " << Report;
        EXPECT_NE(Report.find("ytm_engine_tests!"), std::string::npos) << "frames aren't symbolized: " << Report;
        // Source locations carry file names only: no folders, so no user or checkout paths.
        EXPECT_EQ(Report.find(":\\"), std::string::npos) << Report;
        if (std::wstring(Kind.Mode) == L"access") {
            EXPECT_NE(Report.find("WriteThroughNull"), std::string::npos) << Report;
        }
    }
}

TEST(CrashReporter, HeaderNamesTheCodeAndPromisesNoMemory) {
    const std::string Header = CrashReporter::FormatHeader(EXCEPTION_ACCESS_VIOLATION, reinterpret_cast<const void*>(0x1234));
    EXPECT_NE(Header.find("0xc0000005 (access violation)"), std::string::npos) << Header;
    EXPECT_NE(Header.find("no memory, cookies or files"), std::string::npos);
    EXPECT_EQ(CrashReporter::DescribeCode(0x12345678ul), "unhandled exception");
    EXPECT_EQ(CrashReporter::DescribeCode(CrashReporter::PureCallCode), "pure virtual function call");
}
#endif
