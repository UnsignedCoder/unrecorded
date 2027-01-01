#include "engine/Public/Stream/JsSandbox.h"

#include <windows.h>
#include <sddl.h>
#include <aclapi.h>
#include <userenv.h>

#include <atomic>
#include <format>
#include <thread>

#pragma comment(lib, "userenv.lib")
#pragma comment(lib, "advapi32.lib")

#include <nlohmann/json.hpp>

#include "engine/Private/Stream/JsBoxReply.h"
#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    constexpr const wchar_t* ContainerName = L"unsignedhx.unrecorded.jsbox";

    /**
     * The C++ runtime DLLs ytm-jsbox.exe imports (dumpbin /dependents). The installer ships them
     * next to it (app-local, Microsoft-signed, so BLOCK_NON_MICROSOFT_BINARIES lets them load).
     */
    constexpr const wchar_t* BoxRuntimeDlls[] = {L"msvcp140.dll", L"vcruntime140.dll", L"vcruntime140_1.dll"};

    /** Adds a read+execute ACE for Sid to File's DACL (no-op if the file is missing; failures are logged by the caller's launch error). */
    void GrantReadExecute(const std::filesystem::path& File, PSID Sid, const TRUSTEE_TYPE Type) {
        PACL OldDacl = nullptr;
        PSECURITY_DESCRIPTOR Descriptor = nullptr;
        if (GetNamedSecurityInfoW(File.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &OldDacl, nullptr, &Descriptor) != ERROR_SUCCESS) {
            return;
        }
        EXPLICIT_ACCESSW Access{};
        Access.grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;
        Access.grfAccessMode = GRANT_ACCESS;
        Access.grfInheritance = NO_INHERITANCE;
        Access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        Access.Trustee.TrusteeType = Type;
        Access.Trustee.ptstrName = static_cast<LPWSTR>(Sid);
        PACL NewDacl = nullptr;
        if (SetEntriesInAclW(1, &Access, OldDacl, &NewDacl) == ERROR_SUCCESS) {
            SetNamedSecurityInfoW(const_cast<LPWSTR>(File.c_str()), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, NewDacl, nullptr);
            LocalFree(NewDacl);
        }
        LocalFree(Descriptor);
    }

    /**
     * Lets the AppContainer load the box: the exe itself (any package, as before) and, for our
     * container only, the app-local C++ runtime DLLs it imports.
     *
     * Neither the per-user install (%LOCALAPPDATA%\Programs, ADR-0086) nor a dev build folder
     * grants "ALL APPLICATION PACKAGES" (S-1-15-2-1) anything; only a Program Files install would.
     * Best effort: a failure here shows up as the box failing to start (fail closed).
     *
     * Found in Windows Sandbox (2026-11-28): the container could not read the runtime DLLs in
     * the per-user install folder, so the loader fell back to System32's copies. A PC with the
     * Visual C++ Redistributable installed has those, so it never showed; a clean Windows doesn't,
     * the box failed to start ("VCRUNTIME140_1.dll was not found") and the app ran on the fallback
     * player. Granting only these files to only our container SID keeps the rest of the install
     * folder unreadable from the box.
     */
    void GrantBoxFiles(const std::filesystem::path& Exe, PSID ContainerSid) {
        PSID AllPackages = nullptr;
        if (ConvertStringSidToSidW(L"S-1-15-2-1", &AllPackages)) {
            GrantReadExecute(Exe, AllPackages, TRUSTEE_IS_WELL_KNOWN_GROUP);
            LocalFree(AllPackages);
        }
        for (const wchar_t* Dll : BoxRuntimeDlls) {
            const std::filesystem::path File = Exe.parent_path() / Dll;
            std::error_code Ec;
            if (std::filesystem::is_regular_file(File, Ec) && !std::filesystem::is_symlink(File, Ec)) {
                GrantReadExecute(File, ContainerSid, TRUSTEE_IS_UNKNOWN);
            }
        }
    }
    /** One reply line from the box, type-checked: the box is hostile once player code runs in it (JsBoxReply.h). */
    JsBoxReply::Parsed ParseBoxReply(const std::string& Line) { return JsBoxReply::Parse(Line); }
} // namespace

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
    RunningBox = 0;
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
    // Fail closed (ADR-0238): a box without its job, or with a limit that didn't apply, never starts.
    State->Job = CreateJobObjectW(nullptr, nullptr);
    if (!State->Job) {
        return MakeError(ErrorCode::Unknown, std::format("could not create the sandbox job ({})", GetLastError()));
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION Limits{};
    Limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_ACTIVE_PROCESS |
                                             JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION |
                                             JOB_OBJECT_LIMIT_PROCESS_TIME;
    // CPU-time cap per box lifetime (a player preprocess is ~6 s; the box is respawned when hit).
    Limits.BasicLimitInformation.PerProcessUserTimeLimit.QuadPart = 300ll * 10'000'000;
    Limits.BasicLimitInformation.ActiveProcessLimit = 1;
    Limits.ProcessMemoryLimit = 512ull * 1024 * 1024; // above the box's own 384 MB JS heap cap
    if (!SetInformationJobObject(State->Job, JobObjectExtendedLimitInformation, &Limits, sizeof(Limits))) {
        return MakeError(ErrorCode::Unknown, std::format("could not set the sandbox job limits ({})", GetLastError()));
    }
    JOBOBJECT_BASIC_UI_RESTRICTIONS Ui{};
    Ui.UIRestrictionsClass = JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_DISPLAYSETTINGS | JOB_OBJECT_UILIMIT_EXITWINDOWS |
                             JOB_OBJECT_UILIMIT_GLOBALATOMS | JOB_OBJECT_UILIMIT_HANDLES | JOB_OBJECT_UILIMIT_READCLIPBOARD |
                             JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS | JOB_OBJECT_UILIMIT_WRITECLIPBOARD;
    if (!SetInformationJobObject(State->Job, JobObjectBasicUIRestrictions, &Ui, sizeof(Ui))) {
        return MakeError(ErrorCode::Unknown, std::format("could not set the sandbox UI restrictions ({})", GetLastError()));
    }

    // --- Pipes (only these two handles will be inherited) ---
    SECURITY_ATTRIBUTES Inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE ChildStdinRead = nullptr;
    HANDLE ChildStdoutWrite = nullptr;
    if (!CreatePipe(&ChildStdinRead, &State->StdinWrite, &Inherit, 0)) {
        return MakeError(ErrorCode::IoError, "pipe creation failed");
    }
    if (!CreatePipe(&State->StdoutRead, &ChildStdoutWrite, &Inherit, 0)) {
        CloseHandle(ChildStdinRead); // the child's end of the first pipe: State only owns our ends
        return MakeError(ErrorCode::IoError, "pipe creation failed");
    }
    // Our ends stay in this process only (the explicit handle list below is the second guard).
    if (!SetHandleInformation(State->StdinWrite, HANDLE_FLAG_INHERIT, 0) || !SetHandleInformation(State->StdoutRead, HANDLE_FLAG_INHERIT, 0)) {
        CloseHandle(ChildStdinRead);
        CloseHandle(ChildStdoutWrite);
        return MakeError(ErrorCode::IoError, "could not make the pipe ends private");
    }

    // --- AppContainer with zero capabilities (ADR-0010b, M6 security pass) ---
    // Low integrity alone still lets an escaped script *read* the user's files (cookies.bin),
    // call DPAPI as the user and open sockets. An AppContainer with no capabilities has no
    // network and no access to the user profile; it is low integrity implicitly. Fail closed:
    // without it, native streaming errors out and the fallback player takes over.
    PSID ContainerSid = nullptr;
    const HRESULT Created = CreateAppContainerProfile(ContainerName, L"Unrecorded JS sandbox", L"Runs YouTube's player JS with no network or file access",
                                                      nullptr, 0, &ContainerSid);
    if (Created == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) {
        DeriveAppContainerSidFromAppContainerName(ContainerName, &ContainerSid);
    }
    if (!ContainerSid) {
        CloseHandle(ChildStdinRead);
        CloseHandle(ChildStdoutWrite);
        return MakeError(ErrorCode::Unknown, std::format("could not create the sandbox AppContainer (0x{:08x})", static_cast<unsigned>(Created)));
    }
    GrantBoxFiles(ExePath, ContainerSid);
    SECURITY_CAPABILITIES Capabilities{};
    Capabilities.AppContainerSid = ContainerSid;
    Capabilities.Capabilities = nullptr; // none: no internetClient, no library or profile access
    Capabilities.CapabilityCount = 0;

    // Process mitigations: no DLLs from remote or low-label locations, Microsoft-signed DLLs
    // only (the box needs nothing else), no legacy extension points; and no child processes.
    DWORD64 Mitigations = PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_REMOTE_ALWAYS_ON |
                          PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_LOW_LABEL_ALWAYS_ON |
                          PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON |
                          PROCESS_CREATION_MITIGATION_POLICY_BLOCK_NON_MICROSOFT_BINARIES_ALWAYS_ON |
                          PROCESS_CREATION_MITIGATION_POLICY_STRICT_HANDLE_CHECKS_ALWAYS_ON;
    // No children at all. The box is launched DETACHED_PROCESS (no console): with CREATE_NO_WINDOW
    // Windows still spawns conhost.exe for a console app, which this policy blocks (0xC0000142).
    DWORD ChildPolicy = PROCESS_CREATION_CHILD_PROCESS_RESTRICTED;

    // --- Launch suspended with an explicit inherited-handle list, assign to job, resume ---
    SIZE_T AttrSize = 0;
    InitializeProcThreadAttributeList(nullptr, 4, 0, &AttrSize); // fails by design, with the size
    std::vector<std::byte> AttrBuffer(AttrSize);
    auto* Attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(AttrBuffer.data());
    if (AttrSize == 0 || !InitializeProcThreadAttributeList(Attributes, 4, 0, &AttrSize)) {
        FreeSid(ContainerSid);
        CloseHandle(ChildStdinRead);
        CloseHandle(ChildStdoutWrite);
        return MakeError(ErrorCode::Unknown, "could not prepare the sandbox launch attributes");
    }
    HANDLE InheritList[] = {ChildStdinRead, ChildStdoutWrite};
    const bool bAttributes =
        UpdateProcThreadAttribute(Attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, InheritList, sizeof(InheritList), nullptr, nullptr) &&
        UpdateProcThreadAttribute(Attributes, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, &Capabilities, sizeof(Capabilities), nullptr, nullptr) &&
        UpdateProcThreadAttribute(Attributes, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, &Mitigations, sizeof(Mitigations), nullptr, nullptr) &&
        UpdateProcThreadAttribute(Attributes, 0, PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY, &ChildPolicy, sizeof(ChildPolicy), nullptr, nullptr);

    STARTUPINFOEXW Startup{};
    Startup.StartupInfo.cb = sizeof(Startup);
    Startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    Startup.StartupInfo.hStdInput = ChildStdinRead;
    Startup.StartupInfo.hStdOutput = ChildStdoutWrite;
    Startup.StartupInfo.hStdError = ChildStdoutWrite;
    Startup.lpAttributeList = Attributes;
    PROCESS_INFORMATION Info{};
    std::wstring CommandLine = L"\"" + ExePath.wstring() + L"\"";
    // A working directory the container can read (our own folder may not grant it).
    wchar_t SystemDir[MAX_PATH] = {};
    const UINT SystemDirLength = GetSystemDirectoryW(SystemDir, MAX_PATH);
    const bool bSystemDir = SystemDirLength > 0 && SystemDirLength < MAX_PATH; // 0 = failed, >= MAX_PATH = didn't fit
    const BOOL bCreated = bAttributes && bSystemDir && CreateProcessW(ExePath.c_str(), CommandLine.data(), nullptr, nullptr, TRUE,
                                                        CREATE_SUSPENDED | DETACHED_PROCESS | EXTENDED_STARTUPINFO_PRESENT, nullptr, SystemDir,
                                                        &Startup.StartupInfo, &Info);
    const DWORD LaunchError = GetLastError();
    DeleteProcThreadAttributeList(Attributes);
    FreeSid(ContainerSid);
    CloseHandle(ChildStdinRead);
    CloseHandle(ChildStdoutWrite);
    if (!bCreated) {
        return MakeError(ErrorCode::Unknown, std::format("jsbox launch failed ({})", LaunchError));
    }
    if (!AssignProcessToJobObject(State->Job, Info.hProcess)) {
        TerminateProcess(Info.hProcess, 1);
        CloseHandle(Info.hThread);
        CloseHandle(Info.hProcess);
        return MakeError(ErrorCode::Unknown, "could not confine jsbox in its job");
    }
    if (ResumeThread(Info.hThread) == static_cast<DWORD>(-1)) {
        // Left suspended, every call would time out instead of failing (ADR-0238).
        const DWORD ResumeError = GetLastError();
        TerminateProcess(Info.hProcess, 1);
        CloseHandle(Info.hThread);
        CloseHandle(Info.hProcess);
        return MakeError(ErrorCode::Unknown, std::format("could not start jsbox ({})", ResumeError));
    }
    CloseHandle(Info.hThread);
    State->Process = Info.hProcess;
    Pimpl = std::move(State);
    RunningBox = ++BoxStarts;
    YTM_LOG(LogStream, Debug, "JS sandbox started (AppContainer, no capabilities, job-confined)");
    return {};
}

Result<std::string> JsSandbox::Roundtrip(const std::string& RequestJson, const std::chrono::milliseconds Timeout) {
    if (Result<void> Started = EnsureStarted(); !Started) {
        return std::unexpected(Started.error());
    }
    const std::string Line = RequestJson + "\n";
    // Requests can be megabytes (a whole player), far more than the pipe buffer: if the child
    // stops reading (wedged in native code, or compromised), a plain WriteFile blocks forever
    // while we hold the resolver's locks. Write on a helper thread with the same deadline;
    // on timeout kill the job (breaks the pipe) and cancel the write.
    {
        std::atomic<bool> bWriteDone{false};
        BOOL bWriteOk = FALSE;
        const HANDLE Pipe = Pimpl->StdinWrite;
        std::thread Writer([&] {
            DWORD Written = 0;
            bWriteOk = WriteFile(Pipe, Line.data(), static_cast<DWORD>(Line.size()), &Written, nullptr) && Written == Line.size();
            bWriteDone = true;
        });
        const auto WriteDeadline = std::chrono::steady_clock::now() + Timeout + std::chrono::milliseconds(500);
        while (!bWriteDone && std::chrono::steady_clock::now() < WriteDeadline) {
            Sleep(1);
        }
        const bool bTimedOut = !bWriteDone;
        if (bTimedOut) {
            TerminateJobObject(Pimpl->Job, 1);
            CancelSynchronousIo(Writer.native_handle());
        }
        Writer.join();
        if (bTimedOut || !bWriteOk) {
            YTM_LOG(LogStream, Warning, "JS sandbox stopped reading its input ({}); killing it", bTimedOut ? "timeout" : "pipe closed");
            Kill();
            return MakeError(bTimedOut ? ErrorCode::Timeout : ErrorCode::IoError, "jsbox did not accept the request");
        }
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
            DWORD ExitCode = 0;
            GetExitCodeProcess(Pimpl->Process, &ExitCode);
            YTM_LOG(LogStream, Warning, "JS sandbox exited with code 0x{:08x}", static_cast<unsigned>(ExitCode));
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
    const JsBoxReply::Parsed Parsed = ParseBoxReply(*Reply);
    if (!Parsed.bOk) {
        return MakeError(ErrorCode::ParseError, "JS load failed: " + Parsed.Error);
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
    const JsBoxReply::Parsed Parsed = ParseBoxReply(*Reply);
    if (!Parsed.bOk) {
        return MakeError(ErrorCode::ParseError, "JS call failed: " + Parsed.Error);
    }
    return Parsed.Value;
}

Result<void> JsSandbox::StallForTest(const std::chrono::milliseconds Sleep, const std::chrono::milliseconds Timeout) {
    std::scoped_lock Lock(Mutex);
    const nlohmann::json Request = {{"id", ++NextId}, {"op", "stall"}, {"ms", Sleep.count()}, {"timeout_ms", Timeout.count()}};
    Result<std::string> Reply = Roundtrip(Request.dump(), Timeout);
    if (!Reply) {
        return std::unexpected(Reply.error());
    }
    const JsBoxReply::Parsed Parsed = ParseBoxReply(*Reply);
    if (!Parsed.bOk) {
        return MakeError(ErrorCode::ParseError, "stall refused: " + Parsed.Error);
    }
    return {};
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
    GetTokenInformation(Token, TokenIntegrityLevel, nullptr, 0, &Size); // fails by design, with the size
    std::vector<std::byte> Buffer(Size);
    // A failed read is an error, not RID 0: 0 is "untrusted", which a test would read as isolated (ADR-0238).
    if (Size < sizeof(TOKEN_MANDATORY_LABEL) || !GetTokenInformation(Token, TokenIntegrityLevel, Buffer.data(), Size, &Size)) {
        CloseHandle(Token);
        return MakeError(ErrorCode::Unknown, "cannot read the child's integrity level");
    }
    const auto* Label = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(Buffer.data());
    const std::uint32_t Rid = *GetSidSubAuthority(Label->Label.Sid, *GetSidSubAuthorityCount(Label->Label.Sid) - 1);
    CloseHandle(Token);
    return Rid;
}

Result<bool> JsSandbox::IsChildInJob() {
    std::scoped_lock Lock(Mutex);
    if (Result<void> Started = EnsureStarted(); !Started) {
        return std::unexpected(Started.error());
    }
    BOOL bInJob = FALSE;
    if (!IsProcessInJob(Pimpl->Process, Pimpl->Job, &bInJob)) {
        return MakeError(ErrorCode::Unknown, std::format("cannot ask whether jsbox is in its job ({})", GetLastError()));
    }
    return bInJob != FALSE;
}

Result<JsSandbox::Isolation> JsSandbox::Inspect() {
    std::scoped_lock Lock(Mutex);
    if (Result<void> Started = EnsureStarted(); !Started) {
        return std::unexpected(Started.error());
    }
    Isolation Out;
    HANDLE Token = nullptr;
    if (!OpenProcessToken(Pimpl->Process, TOKEN_QUERY, &Token)) {
        return MakeError(ErrorCode::Unknown, "cannot open child token");
    }
    DWORD IsContainer = 0;
    DWORD Size = sizeof(IsContainer);
    if (!GetTokenInformation(Token, TokenIsAppContainer, &IsContainer, Size, &Size)) {
        CloseHandle(Token);
        return MakeError(ErrorCode::Unknown, "cannot read the child's token");
    }
    Out.bAppContainer = IsContainer != 0;
    Size = 0;
    GetTokenInformation(Token, TokenCapabilities, nullptr, 0, &Size);
    if (Size >= sizeof(TOKEN_GROUPS)) {
        std::vector<std::byte> Buffer(Size);
        if (GetTokenInformation(Token, TokenCapabilities, Buffer.data(), Size, &Size)) {
            Out.CapabilityCount = reinterpret_cast<TOKEN_GROUPS*>(Buffer.data())->GroupCount;
        }
    }
    CloseHandle(Token);
    PROCESS_MITIGATION_CHILD_PROCESS_POLICY Child{};
    if (GetProcessMitigationPolicy(Pimpl->Process, ProcessChildProcessPolicy, &Child, sizeof(Child))) {
        Out.bChildProcessesBlocked = Child.NoChildProcessCreation != 0;
    }
    PROCESS_MITIGATION_BINARY_SIGNATURE_POLICY Signature{};
    if (GetProcessMitigationPolicy(Pimpl->Process, ProcessSignaturePolicy, &Signature, sizeof(Signature))) {
        Out.bMicrosoftSignedOnly = Signature.MicrosoftSignedOnly != 0;
    }
    // The job limits as the kernel holds them, not as we asked for them (ADR-0238).
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION Limits{};
    if (QueryInformationJobObject(Pimpl->Job, JobObjectExtendedLimitInformation, &Limits, sizeof(Limits), nullptr)) {
        Out.JobLimitFlags = Limits.BasicLimitInformation.LimitFlags;
        Out.JobProcessMemoryLimit = Limits.ProcessMemoryLimit;
        Out.JobActiveProcessLimit = Limits.BasicLimitInformation.ActiveProcessLimit;
    }
    JOBOBJECT_BASIC_UI_RESTRICTIONS Ui{};
    if (QueryInformationJobObject(Pimpl->Job, JobObjectBasicUIRestrictions, &Ui, sizeof(Ui), nullptr)) {
        Out.JobUiRestrictions = Ui.UIRestrictionsClass;
    }
    return Out;
}

// The desktop box is a child process: no platform host, and the job lives as long as the engine.
void JsSandbox::SetPlatformHost(std::shared_ptr<IAndroidHost>) {}
void JsSandbox::SetIdleTimeout(std::chrono::milliseconds) {}

Result<void> JsSandbox::Reset() {
    std::scoped_lock Lock(Mutex);
    Result<std::string> Reply = Roundtrip(nlohmann::json({{"id", ++NextId}, {"op", "reset"}}).dump(), std::chrono::milliseconds(1000));
    return Reply ? Result<void>{} : std::unexpected(Reply.error());
}

} // namespace unsignedhx
