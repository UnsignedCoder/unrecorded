#include "tests/engine/Jam/JamServerProcess.h"

#include <chrono>
#include <filesystem>
#include <format>
#include <thread>
#include <vector>

#include <windows.h>
#include <tlhelp32.h>

#include <nlohmann/json.hpp>

namespace unsignedhx::Testing {

namespace {
    std::wstring Widen(const std::string& Text) {
        const int Size = MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), nullptr, 0);
        std::wstring Out(static_cast<std::size_t>(Size), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), Out.data(), Size);
        return Out;
    }

    void ForEachThread(const std::uint32_t Pid, const bool bSuspend) {
        HANDLE Snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (Snap == INVALID_HANDLE_VALUE) {
            return;
        }
        THREADENTRY32 Entry{};
        Entry.dwSize = sizeof(Entry);
        for (BOOL bOk = Thread32First(Snap, &Entry); bOk; bOk = Thread32Next(Snap, &Entry)) {
            if (Entry.th32OwnerProcessID != Pid) {
                continue;
            }
            if (HANDLE T = OpenThread(THREAD_SUSPEND_RESUME, FALSE, Entry.th32ThreadID)) {
                if (bSuspend) {
                    SuspendThread(T);
                } else {
                    ResumeThread(T);
                }
                CloseHandle(T);
            }
        }
        CloseHandle(Snap);
    }
} // namespace

JamServerProcess::~JamServerProcess() { Stop(); }

bool JamServerProcess::IsAvailable(std::string& OutWhy) {
    if (!std::filesystem::exists(std::filesystem::path(YTM_JAM_SERVER_DIR) / "node_modules" / "ws" / "package.json")) {
        OutWhy = "server/jam/node_modules is missing (run npm ci in server/jam)";
        return false;
    }
    wchar_t NodePath[MAX_PATH]{};
    if (SearchPathW(nullptr, L"node.exe", nullptr, MAX_PATH, NodePath, nullptr) == 0) {
        OutWhy = "node is not on PATH";
        return false;
    }
    return true;
}

bool JamServerProcess::Start(const std::map<std::string, std::string>& Env, std::string& OutWhy) {
    const std::filesystem::path ServerDir = std::filesystem::path(YTM_JAM_SERVER_DIR);
    if (!IsAvailable(OutWhy)) {
        return false;
    }
    wchar_t NodePath[MAX_PATH]{};
    if (SearchPathW(nullptr, L"node.exe", nullptr, MAX_PATH, NodePath, nullptr) == 0) {
        OutWhy = "node is not on PATH";
        return false;
    }

    // Environment: ours plus the given JAM_* variables (a double-null-terminated block).
    std::wstring Block;
    if (wchar_t* Current = GetEnvironmentStringsW()) {
        for (const wchar_t* P = Current; *P; P += wcslen(P) + 1) {
            const std::wstring Entry = P;
            if (Entry.starts_with(L"JAM_")) {
                continue;
            }
            Block += Entry;
            Block.push_back(L'\0');
        }
        FreeEnvironmentStringsW(Current);
    }
    std::map<std::string, std::string> All = {{"JAM_HOST", "127.0.0.1"}, {"JAM_PORT", "0"}, {"JAM_LOG_LEVEL", "info"}};
    for (const auto& [K, V] : Env) {
        All[K] = V;
    }
    for (const auto& [K, V] : All) {
        Block += Widen(K + "=" + V);
        Block.push_back(L'\0');
    }
    Block.push_back(L'\0');

    SECURITY_ATTRIBUTES Sa{sizeof(Sa), nullptr, TRUE};
    HANDLE ReadEnd = nullptr;
    HANDLE WriteEnd = nullptr;
    if (!CreatePipe(&ReadEnd, &WriteEnd, &Sa, 0)) {
        OutWhy = "CreatePipe failed";
        return false;
    }
    SetHandleInformation(ReadEnd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW Si{};
    Si.cb = sizeof(Si);
    Si.dwFlags = STARTF_USESTDHANDLES;
    Si.hStdOutput = WriteEnd;
    Si.hStdError = WriteEnd;
    Si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    // A kill-on-close job: if the test runner crashes or is killed (a ctest timeout), the
    // kernel closes the job handle and node dies with it instead of keeping its port and Redis
    // connections as an orphan. The process starts suspended so it is in the job before it runs.
    HANDLE NewJob = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION Limits{};
    Limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!NewJob || !SetInformationJobObject(NewJob, JobObjectExtendedLimitInformation, &Limits, sizeof(Limits))) {
        if (NewJob) {
            CloseHandle(NewJob);
        }
        CloseHandle(ReadEnd);
        CloseHandle(WriteEnd);
        OutWhy = "could not create a job object for node";
        return false;
    }
    PROCESS_INFORMATION Pi{};
    std::wstring Command = std::format(L"\"{}\" src/main.ts", NodePath);
    const std::wstring Dir = ServerDir.wstring();
    const BOOL bStarted = CreateProcessW(nullptr, Command.data(), nullptr, nullptr, TRUE, CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW | CREATE_SUSPENDED,
                                         Block.data(), Dir.c_str(), &Si, &Pi);
    CloseHandle(WriteEnd);
    if (!bStarted) {
        CloseHandle(ReadEnd);
        CloseHandle(NewJob);
        OutWhy = "could not start node";
        return false;
    }
    if (!AssignProcessToJobObject(NewJob, Pi.hProcess)) {
        TerminateProcess(Pi.hProcess, 1);
        CloseHandle(Pi.hThread);
        CloseHandle(Pi.hProcess);
        CloseHandle(ReadEnd);
        CloseHandle(NewJob);
        OutWhy = "could not put node in its job object";
        return false;
    }
    ResumeThread(Pi.hThread);
    CloseHandle(Pi.hThread);
    Job = NewJob;
    Process = Pi.hProcess;
    Pid = Pi.dwProcessId;
    StdoutRead = ReadEnd;

    // Read lines until server.listening (one JSON object per line).
    std::string Buffer;
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (std::chrono::steady_clock::now() < Deadline) {
        DWORD Available = 0;
        if (!PeekNamedPipe(ReadEnd, nullptr, 0, nullptr, &Available, nullptr)) {
            break;
        }
        if (Available == 0) {
            if (WaitForSingleObject(Process, 0) == WAIT_OBJECT_0) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        std::vector<char> Chunk(Available);
        DWORD Read = 0;
        ReadFile(ReadEnd, Chunk.data(), Available, &Read, nullptr);
        Buffer.append(Chunk.data(), Read);
        for (std::size_t Nl; (Nl = Buffer.find('\n')) != std::string::npos;) {
            const std::string Line = Buffer.substr(0, Nl);
            Buffer.erase(0, Nl + 1);
            const nlohmann::json J = nlohmann::json::parse(Line, nullptr, false);
            if (J.is_object() && J.value("event", "") == "server.listening" && J.contains("port")) {
                Port = J["port"].get<int>();
                // Keep draining stdout so the server never blocks on a full pipe.
                std::thread([H = ReadEnd] {
                    char Sink[4096];
                    DWORD N = 0;
                    while (ReadFile(H, Sink, sizeof(Sink), &N, nullptr) && N > 0) {
                    }
                    CloseHandle(H);
                }).detach();
                StdoutRead = nullptr;
                return true;
            }
        }
    }
    OutWhy = "the server didn't report server.listening: " + Buffer.substr(0, 400);
    Stop();
    return false;
}

std::string JamServerProcess::Url() const { return std::format("ws://127.0.0.1:{}", Port); }

void JamServerProcess::Suspend() {
    if (Pid != 0) {
        ForEachThread(Pid, true);
    }
}

void JamServerProcess::Resume() {
    if (Pid != 0) {
        ForEachThread(Pid, false);
    }
}

void JamServerProcess::Stop() {
    if (Process) {
        TerminateProcess(Process, 1);
        WaitForSingleObject(Process, 5000);
        CloseHandle(Process);
        Process = nullptr;
    }
    if (Job) {
        CloseHandle(Job); // kill-on-close: anything node started goes too
        Job = nullptr;
    }
    if (StdoutRead) {
        CloseHandle(StdoutRead);
        StdoutRead = nullptr;
    }
    // A stopped server has no id: a later Suspend/Resume must not touch whatever process
    // Windows gives this pid next.
    Pid = 0;
    Port = 0;
}

} // namespace unsignedhx::Testing
