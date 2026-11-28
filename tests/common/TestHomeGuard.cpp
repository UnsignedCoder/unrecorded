// Keeps every test executable away from the user's real profile unless a live test asks for it,
// and gives every test process a home of its own (ADR-0214).
//
// A test binary started by hand (or by a script that forgot the variable) would otherwise resolve
// Paths to the real %APPDATA% and %LOCALAPPDATA%: a sign-out test then deletes the real
// cookies.bin and engine tests write a queue, history and cache key there (seen 2026-11-27).
// ctest also runs every gtest case as its own process, in parallel: with one shared test-home,
// one case's queue.json, settings or page cache landed in another's (EngineApi.QueueSurvivesARestart
// and the page frame tests failed under the full parallel run, passed alone). This runs before
// main(), so before Paths is initialised:
//   - YTM_DESKTOP_HOME already set by the caller: nothing changes (a deliberate choice).
//   - The command line selects only LIVE_ tests (ctest runs each live test with
//     --gtest_filter=Suite.LIVE_Name), or YTM_TESTS_USE_REAL_PROFILE=1: the real profile is used,
//     as live tests need the signed-in session.
//   - Anything else: YTM_DESKTOP_HOME is set to a folder of this process's own,
//     <root>\p<pid>, where <root> is YTM_TEST_HOME_ROOT (ctest sets <build>/test-home) or
//     %TEMP%\ytm-tests-home. It starts empty and is removed when the process exits.
#ifdef _WIN32
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {
    bool HasVariable(const wchar_t* Name) {
        return GetEnvironmentVariableW(Name, nullptr, 0) > 0;
    }

    std::wstring Variable(const wchar_t* Name) {
        wchar_t Buffer[MAX_PATH]{};
        const DWORD Length = GetEnvironmentVariableW(Name, Buffer, MAX_PATH);
        return Length > 0 && Length < MAX_PATH ? std::wstring(Buffer, Length) : std::wstring();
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

    /**
     * Deletes Folder and what is in it, never following a reparse point (a junction or link is
     * removed as a link, its target untouched: the WebView2 runtime lesson in docs/BUILD.md).
     */
    void RemoveTree(const std::wstring& Folder) {
        WIN32_FIND_DATAW Found{};
        const HANDLE Search = FindFirstFileW((Folder + L"\\*").c_str(), &Found);
        if (Search != INVALID_HANDLE_VALUE) {
            do {
                const std::wstring Name = Found.cFileName;
                if (Name == L"." || Name == L"..") {
                    continue;
                }
                const std::wstring Path = Folder + L"\\" + Name;
                const bool bDirectory = (Found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                const bool bReparse = (Found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
                if (bDirectory && !bReparse) {
                    RemoveTree(Path);
                } else if (bDirectory) {
                    RemoveDirectoryW(Path.c_str()); // the link only
                } else {
                    SetFileAttributesW(Path.c_str(), FILE_ATTRIBUTE_NORMAL);
                    DeleteFileW(Path.c_str());
                }
            } while (FindNextFileW(Search, &Found));
            FindClose(Search);
        }
        RemoveDirectoryW(Folder.c_str());
    }

    /** Removes p<pid> homes under Root whose process is gone (one that crashed or kept a file open at exit). */
    void PruneDeadHomes(const std::wstring& Root) {
        WIN32_FIND_DATAW Found{};
        const HANDLE Search = FindFirstFileW((Root + L"\\p*").c_str(), &Found);
        if (Search == INVALID_HANDLE_VALUE) {
            return;
        }
        do {
            const std::wstring Name = Found.cFileName;
            if ((Found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 || (Found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 || Name.size() < 2 ||
                Name.find_first_not_of(L"0123456789", 1) != std::wstring::npos) {
                continue;
            }
            const DWORD Pid = static_cast<DWORD>(std::wcstoul(Name.c_str() + 1, nullptr, 10));
            if (Pid == GetCurrentProcessId()) {
                continue;
            }
            const HANDLE Process = OpenProcess(SYNCHRONIZE, FALSE, Pid);
            const bool bAlive = Process != nullptr ? WaitForSingleObject(Process, 0) == WAIT_TIMEOUT : GetLastError() == ERROR_ACCESS_DENIED;
            if (Process) {
                CloseHandle(Process);
            }
            if (!bAlive) {
                RemoveTree(Root + L"\\" + Name);
            }
        } while (FindNextFileW(Search, &Found));
        FindClose(Search);
    }

    struct TestHomeGuard {
        /** The per-process home this guard made (removed on exit), or empty. */
        std::wstring Made;

        TestHomeGuard() {
            if (HasVariable(L"YTM_DESKTOP_HOME")) {
                return;
            }
            wchar_t Flag[8]{};
            if ((GetEnvironmentVariableW(L"YTM_TESTS_USE_REAL_PROFILE", Flag, 8) > 0 && Flag[0] == L'1') || OnlyLiveTestsSelected()) {
                return;
            }
            std::wstring Root = Variable(L"YTM_TEST_HOME_ROOT");
            const bool bFromCtest = !Root.empty();
            if (Root.empty()) {
                wchar_t Temp[MAX_PATH]{};
                const DWORD Length = GetTempPathW(MAX_PATH, Temp);
                if (Length == 0 || Length >= MAX_PATH) {
                    std::fputs("TestHomeGuard: no temp folder; refusing to run against the real profile\n", stderr);
                    std::_Exit(3);
                }
                Root = std::wstring(Temp) + L"ytm-tests-home";
            }
            for (wchar_t& C : Root) {
                C = C == L'/' ? L'\\' : C;
            }
            while (!Root.empty() && Root.back() == L'\\') {
                Root.pop_back();
            }
            CreateDirectoryW(Root.c_str(), nullptr);
            PruneDeadHomes(Root);
            // A process id is unique among running processes; a folder left by a crashed run
            // with the same id is emptied first, so every process starts from an empty home.
            const std::wstring Home = Root + L"\\p" + std::to_wstring(GetCurrentProcessId());
            RemoveTree(Home);
            if (!CreateDirectoryW(Home.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
                std::fputs("TestHomeGuard: could not create the test home; refusing to run against the real profile\n", stderr);
                std::_Exit(3);
            }
            Made = Home;
            SetEnvironmentVariableW(L"YTM_DESKTOP_HOME", Home.c_str()); // what Paths reads (and child processes inherit)
            _wputenv_s(L"YTM_DESKTOP_HOME", Home.c_str());              // and the CRT copy (Qt's qgetenv)
            if (!bFromCtest) {
                std::fwprintf(stderr, L"TestHomeGuard: YTM_DESKTOP_HOME was not set; using %ls (not your real profile)\n", Home.c_str());
            }
        }

        ~TestHomeGuard() {
            // Set YTM_TESTS_KEEP_HOME=1 to look at what a test left behind.
            wchar_t Keep[8]{};
            if (!Made.empty() && !(GetEnvironmentVariableW(L"YTM_TESTS_KEEP_HOME", Keep, 8) > 0 && Keep[0] == L'1')) {
                RemoveTree(Made);
            }
        }
    };

    const TestHomeGuard Guard;
} // namespace
#endif
