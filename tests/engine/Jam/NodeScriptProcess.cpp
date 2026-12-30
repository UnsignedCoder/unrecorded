#include "tests/engine/Jam/NodeScriptProcess.h"

#if defined(_WIN32)
#include <chrono>
#include <format>
#include <thread>
#include <vector>

#include <windows.h>

namespace unsignedhx::Testing {

namespace {
    bool FindNode(std::wstring& OutPath) {
        wchar_t NodePath[MAX_PATH]{};
        if (SearchPathW(nullptr, L"node.exe", nullptr, MAX_PATH, NodePath, nullptr) == 0) {
            return false;
        }
        OutPath = NodePath;
        return true;
    }
} // namespace

NodeScriptProcess::~NodeScriptProcess() { Stop(); }

bool NodeScriptProcess::IsAvailable(std::string& OutWhy) {
    std::wstring Ignored;
    if (!FindNode(Ignored)) {
        OutWhy = "node is not on PATH";
        return false;
    }
    return true;
}

bool NodeScriptProcess::Start(const std::filesystem::path& Script, std::string& OutFirstLine, std::string& OutWhy) {
    std::wstring Node;
    if (!FindNode(Node)) {
        OutWhy = "node is not on PATH";
        return false;
    }
    SECURITY_ATTRIBUTES Sa{sizeof(Sa), nullptr, TRUE};
    HANDLE OutRead = nullptr;
    HANDLE OutWrite = nullptr;
    HANDLE InRead = nullptr;
    HANDLE InWrite = nullptr;
    if (!CreatePipe(&OutRead, &OutWrite, &Sa, 0)) {
        OutWhy = "CreatePipe failed";
        return false;
    }
    if (!CreatePipe(&InRead, &InWrite, &Sa, 0)) {
        CloseHandle(OutRead);
        CloseHandle(OutWrite);
        OutWhy = "CreatePipe failed";
        return false;
    }
    SetHandleInformation(OutRead, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(InWrite, HANDLE_FLAG_INHERIT, 0);
    HANDLE NewJob = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION Limits{};
    Limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    const auto Fail = [&](const char* Why) {
        for (HANDLE H : {OutRead, OutWrite, InRead, InWrite, NewJob}) {
            if (H) {
                CloseHandle(H);
            }
        }
        OutWhy = Why;
        return false;
    };
    if (!NewJob || !SetInformationJobObject(NewJob, JobObjectExtendedLimitInformation, &Limits, sizeof(Limits))) {
        return Fail("could not create a job object for node");
    }
    STARTUPINFOW Si{};
    Si.cb = sizeof(Si);
    Si.dwFlags = STARTF_USESTDHANDLES;
    Si.hStdOutput = OutWrite;
    Si.hStdError = OutWrite;
    Si.hStdInput = InRead;
    PROCESS_INFORMATION Pi{};
    std::wstring Command = std::format(L"\"{}\" \"{}\"", Node, Script.wstring());
    if (!CreateProcessW(nullptr, Command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &Si, &Pi)) {
        return Fail("could not start node");
    }
    if (!AssignProcessToJobObject(NewJob, Pi.hProcess)) {
        TerminateProcess(Pi.hProcess, 1);
        CloseHandle(Pi.hThread);
        CloseHandle(Pi.hProcess);
        return Fail("could not put node in its job object");
    }
    ResumeThread(Pi.hThread);
    CloseHandle(Pi.hThread);
    CloseHandle(OutWrite);
    CloseHandle(InRead);
    Job = NewJob;
    Process = Pi.hProcess;
    StdinWrite = InWrite;

    std::string Buffer;
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (std::chrono::steady_clock::now() < Deadline) {
        DWORD Available = 0;
        if (!PeekNamedPipe(OutRead, nullptr, 0, nullptr, &Available, nullptr)) {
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
        ReadFile(OutRead, Chunk.data(), Available, &Read, nullptr);
        Buffer.append(Chunk.data(), Read);
        if (const std::size_t Nl = Buffer.find('\n'); Nl != std::string::npos) {
            OutFirstLine = Buffer.substr(0, Nl);
            // Keep draining stdout so the script never blocks on a full pipe.
            std::thread([H = OutRead] {
                char Sink[4096];
                DWORD N = 0;
                while (ReadFile(H, Sink, sizeof(Sink), &N, nullptr) && N > 0) {
                }
                CloseHandle(H);
            }).detach();
            return true;
        }
    }
    CloseHandle(OutRead);
    OutWhy = "the script printed nothing: " + Buffer.substr(0, 400);
    Stop();
    return false;
}

void NodeScriptProcess::Stop() {
    if (StdinWrite) {
        CloseHandle(StdinWrite);
        StdinWrite = nullptr;
    }
    if (Process) {
        if (WaitForSingleObject(Process, 2000) != WAIT_OBJECT_0) {
            TerminateProcess(Process, 1);
            WaitForSingleObject(Process, 5000);
        }
        CloseHandle(Process);
        Process = nullptr;
    }
    if (Job) {
        CloseHandle(Job);
        Job = nullptr;
    }
}

} // namespace unsignedhx::Testing
#else
// No node on the device (the Android emulator run, 14.1.9): the host starts the server and the
// test reads its first line from YTM_JAM_CONFORMANCE_SERVER (tools/android/jam-conformance.ps1).
namespace unsignedhx::Testing {

NodeScriptProcess::~NodeScriptProcess() { Stop(); }

bool NodeScriptProcess::IsAvailable(std::string& OutWhy) {
    OutWhy = "this platform's tests don't start node; start the server on the host and set YTM_JAM_CONFORMANCE_SERVER (tools/android/jam-conformance.ps1)";
    return false;
}

bool NodeScriptProcess::Start(const std::filesystem::path&, std::string&, std::string& OutWhy) { return IsAvailable(OutWhy); }

void NodeScriptProcess::Stop() {}

} // namespace unsignedhx::Testing
#endif
