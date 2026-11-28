// Keeps every test executable away from the user's real profile unless a live test asks for it.
//
// ctest gives the unit tests YTM_DESKTOP_HOME=<build>/test-home, but a test binary started by hand
// (or by a script that forgot the variable) would otherwise resolve Paths to the real %APPDATA%
// and %LOCALAPPDATA%: a sign-out test then deletes the real cookies.bin and engine tests write a
// queue, history and cache key there (seen 2026-11-27). This runs before main(), so before Paths
// is initialised:
//   - YTM_DESKTOP_HOME already set: nothing changes.
//   - YTM_TESTS_USE_REAL_PROFILE=1 (set only by the `win-debug-live` test preset, or by hand): the
//     real profile is used, as live tests need the signed-in session.
//   - A command line that selects only LIVE_ tests is NOT enough on its own any more (2026-11-28):
//     a `ctest -R` pattern can match a live test by accident (it happened: an agent's rerun played
//     a song on the user's account). Without the opt-in, live tests get the temp home and fail
//     signed out, which is the safe direction; a notice says how to opt in.
//   - Anything else: YTM_DESKTOP_HOME is set to %TEMP%\ytm-tests-home and a notice is printed.
#ifdef _WIN32
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {
    bool HasVariable(const wchar_t* Name) {
        return GetEnvironmentVariableW(Name, nullptr, 0) > 0;
    }

    bool OnlyLiveTestsSelected() {
        const std::wstring Line = GetCommandLineW();
        const std::size_t Filter = Line.find(L"--gtest_filter=");
        if (Filter == std::wstring::npos) {
            return false;
        }
        const std::size_t End = Line.find(L' ', Filter);
        const std::wstring Value = Line.substr(Filter, End == std::wstring::npos ? std::wstring::npos : End - Filter);
        return Value.find(L"LIVE_") != std::wstring::npos && Value.find(L'*') == std::wstring::npos;
    }

    struct TestHomeGuard {
        TestHomeGuard() {
            if (HasVariable(L"YTM_DESKTOP_HOME")) {
                return;
            }
            wchar_t Flag[8]{};
            if (GetEnvironmentVariableW(L"YTM_TESTS_USE_REAL_PROFILE", Flag, 8) > 0 && Flag[0] == L'1') {
                return;
            }
            if (OnlyLiveTestsSelected()) {
                std::fputs("TestHomeGuard: live test selected without YTM_TESTS_USE_REAL_PROFILE=1; running it against a temp home "
                           "(use `ctest --preset win-debug-live` to run live tests deliberately)\n",
                           stderr);
            }
            wchar_t Temp[MAX_PATH]{};
            const DWORD Length = GetTempPathW(MAX_PATH, Temp);
            if (Length == 0 || Length >= MAX_PATH) {
                std::fputs("TestHomeGuard: no temp folder; refusing to run against the real profile\n", stderr);
                std::_Exit(3);
            }
            const std::wstring Home = std::wstring(Temp) + L"ytm-tests-home";
            CreateDirectoryW(Home.c_str(), nullptr);
            SetEnvironmentVariableW(L"YTM_DESKTOP_HOME", Home.c_str()); // what Paths reads
            _wputenv_s(L"YTM_DESKTOP_HOME", Home.c_str());              // and the CRT copy (Qt's qgetenv)
            std::fwprintf(stderr, L"TestHomeGuard: YTM_DESKTOP_HOME was not set; using %ls (not your real profile)\n", Home.c_str());
        }
    };

    const TestHomeGuard Guard;
} // namespace
#endif
