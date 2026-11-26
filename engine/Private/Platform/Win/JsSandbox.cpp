#include "engine/Public/Stream/JsSandbox.h"

#include <windows.h>
#include <sddl.h>

#include <format>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

struct JsSandbox::Impl {
    HANDLE Job = nullptr;
    HANDLE Process = nullptr;
    HANDLE StdinWrite = nullptr;
    HANDLE StdoutRead = nullptr;
    std::string Buffer; // partial stdout data
    ~Impl() {
        for (HANDLE H : {StdinWrite, StdoutRead, Process, Job}) {
            if (H) { CloseHandle(H); }
        }
    }
};

JsSandbox::JsSandbox(std::filesystem::path InExePath) : ExePath(std::move(InExePath)) {}

JsSandbox::~JsSandbox() {
    std::scoped_lock Lock(Mutex);
    Kill();
}

std::filesystem::path JsSandbox::DefaultExePath() {
    wchar_t Buffer[MAX_PATH * 2];
    const DWORD Length = GetModuleFileNameW(nullptr, Buffer, static_cast<DWORD>(std::size(Buffer)));
    return std::filesystem::path(std::wstring(Buffer, Length)).parent_path() / L"ytm-jsbox.exe";
}

void JsSandbox::Kill() {
    if (Pimpl && Pimpl->Job) {
        TerminateJobObject(Pimpl->Job, 1); // closing the job (KILL_ON_JOB_CLOSE) would also do it
    }
    Pimpl.reset();
}

Result<void> JsSandbox::EnsureStarted() {
    if (Pimpl && Pimpl->Process && WaitForSingleObject(Pimpl->Process, 0) == WAIT_TIMEOUT) {
        return {};
    }
    Kill();
    if (!std::filesystem::exists(ExePath)) {
        return MakeError(ErrorCode::NotFound, "ytm-jsbox.exe not found next to the application");
    }
    auto State = std::make_unique<Impl>();

    // --- Job object: memory cap, single process, UI restrictions, kill on close ---
    State->Job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION Limits{};
    Limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_ACTIVE_PROCESS |
                                             JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    Limits.BasicLimitInformation.ActiveProcessLimit = 1;
    Limits.ProcessMemoryLimit = 512ull * 1024 * 1024; // above the box's own 384 MB JS heap cap
    SetInformationJobObject(State->Job, JobObjectExtendedLimitInformation, &Limits, sizeof(Limits));
    JOBOBJECT_BASIC_UI_RESTRICTIONS Ui{};
    Ui.UIRestrictionsClass = JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_DISPLAYSETTINGS | JOB_OBJECT_UILIMIT_EXITWINDOWS |
                             JOB_OBJECT_UILIMIT_GLOBALATOMS | JOB_OBJECT_UILIMIT_HANDLES | JOB_OBJECT_UILIMIT_READCLIPBOARD |
                             JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS | JOB_OBJECT_UILIMIT_WRITECLIPBOARD;
    SetInformationJobObject(State->Job, JobObjectBasicUIRestrictions, &Ui, sizeof(Ui));

    // --- Pipes (only these two handles will be inherited) ---
    SECURITY_ATTRIBUTES Inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE ChildStdinRead = nullptr;
    HANDLE ChildStdoutWrite = nullptr;
    if (!CreatePipe(&ChildStdinRead, &State->StdinWrite, &Inherit, 0) || !CreatePipe(&State->StdoutRead, &ChildStdoutWrite, &Inherit, 0)) {
        return MakeError(ErrorCode::IoError, "pipe creation failed");
    }
    SetHandleInformation(State->StdinWrite, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(State->StdoutRead, HANDLE_FLAG_INHERIT, 0);

    // --- Low-integrity primary token ---
    HANDLE Current = nullptr;
    HANDLE LowToken = nullptr;
    PSID LowSid = nullptr;
    const auto CleanupToken = [&] {
        if (LowSid) { LocalFree(LowSid); }
        if (LowToken) { CloseHandle(LowToken); }
        if (Current) { CloseHandle(Current); }
    };
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_ADJUST_DEFAULT | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY, &Current) ||
        !DuplicateTokenEx(Current, 0, nullptr, SecurityImpersonation, TokenPrimary, &LowToken) ||
        !ConvertStringSidToSidW(L"S-1-16-4096", &LowSid)) { // Low Mandatory Level
        CleanupToken();
        CloseHandle(ChildStdinRead);
        CloseHandle(ChildStdoutWrite);
        return MakeError(ErrorCode::Unknown, "could not create low-integrity token");
    }
    TOKEN_MANDATORY_LABEL Label{};
    Label.Label.Attributes = SE_GROUP_INTEGRITY;
    Label.Label.Sid = LowSid;
    SetTokenInformation(LowToken, TokenIntegrityLevel, &Label, sizeof(Label) + GetLengthSid(LowSid));

    // --- Launch suspended with an explicit inherited-handle list, assign to job, resume ---
    SIZE_T AttrSize = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &AttrSize);
    std::vector<std::byte> AttrBuffer(AttrSize);
    auto* Attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(AttrBuffer.data());
    InitializeProcThreadAttributeList(Attributes, 1, 0, &AttrSize);
    HANDLE InheritList[] = {ChildStdinRead, ChildStdoutWrite};
    UpdateProcThreadAttribute(Attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, InheritList, sizeof(InheritList), nullptr, nullptr);

    STARTUPINFOEXW Startup{};
    Startup.StartupInfo.cb = sizeof(Startup);
    Startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    Startup.StartupInfo.hStdInput = ChildStdinRead;
    Startup.StartupInfo.hStdOutput = ChildStdoutWrite;
    Startup.StartupInfo.hStdError = ChildStdoutWrite;
    Startup.lpAttributeList = Attributes;
    PROCESS_INFORMATION Info{};
    std::wstring CommandLine = L"\"" + ExePath.wstring() + L"\"";
    const BOOL bCreated = CreateProcessAsUserW(LowToken, ExePath.c_str(), CommandLine.data(), nullptr, nullptr, TRUE,
                                               CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                                               ExePath.parent_path().c_str(), &Startup.StartupInfo, &Info);
    DeleteProcThreadAttributeList(Attributes);
    CloseHandle(ChildStdinRead);
    CloseHandle(ChildStdoutWrite);
    CleanupToken();
    if (!bCreated) {
        return MakeError(ErrorCode::Unknown, std::format("jsbox launch failed ({})", GetLastError()));
    }
    if (!AssignProcessToJobObject(State->Job, Info.hProcess)) {
        TerminateProcess(Info.hProcess, 1);
        CloseHandle(Info.hThread);
        CloseHandle(Info.hProcess);
        return MakeError(ErrorCode::Unknown, "could not confine jsbox in its job");
    }
    ResumeThread(Info.hThread);
    CloseHandle(Info.hThread);
    State->Process = Info.hProcess;
    Pimpl = std::move(State);
    YTM_LOG(LogStream, Debug, "JS sandbox started (low integrity, job-confined)");
    return {};
}

Result<std::string> JsSandbox::Roundtrip(const std::string& RequestJson, const std::chrono::milliseconds Timeout) {
    if (Result<void> Started = EnsureStarted(); !Started) {
        return std::unexpected(Started.error());
    }
    const std::string Line = RequestJson + "\n";
    DWORD Written = 0;
    if (!WriteFile(Pimpl->StdinWrite, Line.data(), static_cast<DWORD>(Line.size()), &Written, nullptr)) {
        Kill();
        return MakeError(ErrorCode::IoError, "jsbox stdin closed");
    }
    // Read until a full line arrives or the host deadline passes (the child's own deadline
    // should fire first; this catches a wedged or killed child).
    const auto Deadline = std::chrono::steady_clock::now() + Timeout + std::chrono::milliseconds(500);
    while (true) {
        if (const std::size_t NewLine = Pimpl->Buffer.find('\n'); NewLine != std::string::npos) {
            std::string Reply = Pimpl->Buffer.substr(0, NewLine);
            Pimpl->Buffer.erase(0, NewLine + 1);
            return Reply;
        }
        DWORD Available = 0;
        if (!PeekNamedPipe(Pimpl->StdoutRead, nullptr, 0, nullptr, &Available, nullptr)) {
            Kill();
            return MakeError(ErrorCode::IoError, "jsbox exited (crash or memory limit)");
        }
        if (Available > 0) {
            std::string Chunk(Available, '\0');
            DWORD Read = 0;
            ReadFile(Pimpl->StdoutRead, Chunk.data(), Available, &Read, nullptr);
            Pimpl->Buffer.append(Chunk.data(), Read);
            if (Pimpl->Buffer.size() > 16 * 1024 * 1024) {
                Kill();
                return MakeError(ErrorCode::IoError, "jsbox reply too large");
            }
            continue;
        }
        if (std::chrono::steady_clock::now() > Deadline) {
            YTM_LOG(LogStream, Warning, "JS sandbox unresponsive; killing and respawning on next call");
            Kill();
            return MakeError(ErrorCode::Timeout, "jsbox timed out");
        }
        Sleep(1);
    }
}

Result<void> JsSandbox::Load(const std::string& Source, const std::chrono::milliseconds Timeout) {
    std::scoped_lock Lock(Mutex);
    const nlohmann::json Request = {{"id", ++NextId}, {"op", "load"}, {"source", Source}, {"timeout_ms", Timeout.count()}};
    Result<std::string> Reply = Roundtrip(Request.dump(), Timeout);
    if (!Reply) {
        return std::unexpected(Reply.error());
    }
    Result<nlohmann::json> Json = ParseJson(*Reply, JsonLimits{.MaxDepth = 4, .MaxBytes = 16 * 1024 * 1024});
    if (!Json || !Json->value("ok", false)) {
        return MakeError(ErrorCode::ParseError, "JS load failed: " + (Json ? Json->value("error", std::string("?")) : *Reply));
    }
    return {};
}

Result<std::string> JsSandbox::Call(const std::string& Function, const std::vector<std::string>& Args, const std::chrono::milliseconds Timeout) {
    std::scoped_lock Lock(Mutex);
    const nlohmann::json Request = {{"id", ++NextId}, {"op", "call"}, {"fn", Function}, {"args", Args}, {"timeout_ms", Timeout.count()}};
    Result<std::string> Reply = Roundtrip(Request.dump(), Timeout);
    if (!Reply) {
        return std::unexpected(Reply.error());
    }
    Result<nlohmann::json> Json = ParseJson(*Reply, JsonLimits{.MaxDepth = 4, .MaxBytes = 16 * 1024 * 1024});
    if (!Json || !Json->value("ok", false)) {
        return MakeError(ErrorCode::ParseError, "JS call failed: " + (Json ? Json->value("error", std::string("?")) : *Reply));
    }
    return Json->value("result", std::string());
}

Result<std::uint32_t> JsSandbox::GetChildIntegrityRid() {
    std::scoped_lock Lock(Mutex);
    if (Result<void> Started = EnsureStarted(); !Started) {
        return std::unexpected(Started.error());
    }
    HANDLE Token = nullptr;
    if (!OpenProcessToken(Pimpl->Process, TOKEN_QUERY, &Token)) {
        return MakeError(ErrorCode::Unknown, "cannot open child token");
    }
    DWORD Size = 0;
    GetTokenInformation(Token, TokenIntegrityLevel, nullptr, 0, &Size);
    std::vector<std::byte> Buffer(Size);
    std::uint32_t Rid = 0;
    if (GetTokenInformation(Token, TokenIntegrityLevel, Buffer.data(), Size, &Size)) {
        const auto* Label = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(Buffer.data());
        Rid = *GetSidSubAuthority(Label->Label.Sid, *GetSidSubAuthorityCount(Label->Label.Sid) - 1);
    }
    CloseHandle(Token);
    return Rid;
}

Result<bool> JsSandbox::IsChildInJob() {
    std::scoped_lock Lock(Mutex);
    if (Result<void> Started = EnsureStarted(); !Started) {
        return std::unexpected(Started.error());
    }
    BOOL bInJob = FALSE;
    IsProcessInJob(Pimpl->Process, Pimpl->Job, &bInJob);
    return bInJob != FALSE;
}

Result<void> JsSandbox::Reset() {
    std::scoped_lock Lock(Mutex);
    Result<std::string> Reply = Roundtrip(nlohmann::json({{"id", ++NextId}, {"op", "reset"}}).dump(), std::chrono::milliseconds(1000));
    return Reply ? Result<void>{} : std::unexpected(Reply.error());
}

} // namespace unsignedhx
