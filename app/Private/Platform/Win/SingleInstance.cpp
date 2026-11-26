#include "app/Public/Platform/Win/SingleInstance.h"

#include <windows.h>
#include <sddl.h>

#include <chrono>
#include <vector>

#include "engine/Public/Core/LogCategories.h"

#pragma comment(lib, "advapi32.lib")

namespace unsignedhx {

namespace {
    /** The current user's SID as text ("S-1-5-21-..."). */
    Result<std::wstring> CurrentUserSid() {
        HANDLE Token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &Token)) {
            return MakeError(ErrorCode::IoError, "OpenProcessToken failed");
        }
        DWORD Size = 0;
        GetTokenInformation(Token, TokenUser, nullptr, 0, &Size);
        std::vector<std::byte> Buffer(Size);
        const BOOL bOk = Size > 0 && GetTokenInformation(Token, TokenUser, Buffer.data(), Size, &Size);
        CloseHandle(Token);
        if (!bOk) {
            return MakeError(ErrorCode::IoError, "GetTokenInformation failed");
        }
        LPWSTR Text = nullptr;
        if (!ConvertSidToStringSidW(reinterpret_cast<const TOKEN_USER*>(Buffer.data())->User.Sid, &Text)) {
            return MakeError(ErrorCode::IoError, "ConvertSidToStringSid failed");
        }
        std::wstring Out(Text);
        LocalFree(Text);
        return Out;
    }

    /** \\.\pipe\<scoped>.<session id>: pipe names are machine-wide, so the session is part of it. */
    std::wstring PipeNameFor(const std::wstring& Scoped) {
        DWORD Session = 0;
        ProcessIdToSessionId(GetCurrentProcessId(), &Session);
        return L"\\\\.\\pipe\\" + Scoped + L"." + std::to_wstring(Session);
    }

    /** Full path of a process's image, or empty. */
    std::wstring ImagePathOf(const DWORD ProcessId) {
        HANDLE Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ProcessId);
        if (!Process) {
            return {};
        }
        std::wstring Path(MAX_PATH * 4, L'\0');
        DWORD Size = static_cast<DWORD>(Path.size());
        const BOOL bOk = QueryFullProcessImageNameW(Process, 0, Path.data(), &Size);
        CloseHandle(Process);
        if (!bOk) {
            return {};
        }
        Path.resize(Size);
        return Path;
    }

    /** Waits for an overlapped operation, the stop event or a timeout. True if it completed. */
    bool WaitIo(HANDLE Pipe, OVERLAPPED& Io, HANDLE StopEvent, const DWORD TimeoutMs, DWORD& OutBytes, DWORD& OutError) {
        const HANDLE Handles[2] = {StopEvent, Io.hEvent};
        const DWORD Wait = WaitForMultipleObjects(2, Handles, FALSE, TimeoutMs);
        if (Wait != WAIT_OBJECT_0 + 1) {
            CancelIoEx(Pipe, &Io);
            GetOverlappedResult(Pipe, &Io, &OutBytes, TRUE); // let the cancel finish before Io goes away
            OutError = Wait == WAIT_OBJECT_0 ? ERROR_OPERATION_ABORTED : WAIT_TIMEOUT;
            return false;
        }
        if (!GetOverlappedResult(Pipe, &Io, &OutBytes, FALSE)) {
            OutError = GetLastError();
            return false;
        }
        OutError = ERROR_SUCCESS;
        return true;
    }
} // namespace

SingleInstance::~SingleInstance() {
    if (StopEvent) {
        SetEvent(static_cast<HANDLE>(StopEvent));
    }
    if (Listener.joinable()) {
        Listener.request_stop();
        Listener.join();
    }
    if (Pipe) {
        CloseHandle(static_cast<HANDLE>(Pipe));
    }
    if (StopEvent) {
        CloseHandle(static_cast<HANDLE>(StopEvent));
    }
    if (Mutex) {
        CloseHandle(static_cast<HANDLE>(Mutex));
    }
}

Result<std::wstring> SingleInstance::UserScopedName(const std::wstring& AppId) {
    if (AppId.empty() || AppId.find(L'\\') != std::wstring::npos) {
        return MakeError(ErrorCode::InvalidArgument, "bad app id");
    }
    Result<std::wstring> Sid = CurrentUserSid();
    if (!Sid) {
        return std::unexpected(Sid.error());
    }
    return AppId + L"." + *Sid;
}

Result<SingleInstance::Role> SingleInstance::Claim(const std::wstring& AppId, std::unique_ptr<SingleInstance>& OutPrimary) {
    Result<std::wstring> Scoped = UserScopedName(AppId);
    if (!Scoped) {
        return std::unexpected(Scoped.error());
    }
    const std::wstring MutexName = L"Local\\" + *Scoped;
    HANDLE Mutex = CreateMutexW(nullptr, FALSE, MutexName.c_str());
    const DWORD Error = GetLastError();
    if (!Mutex) {
        // ERROR_ACCESS_DENIED: someone else owns an object of that name. Don't forward to it.
        return MakeError(ErrorCode::IoError, "CreateMutex failed: " + std::to_string(Error));
    }
    if (Error == ERROR_ALREADY_EXISTS) {
        CloseHandle(Mutex);
        return Role::Secondary;
    }
    auto Self = std::unique_ptr<SingleInstance>(new SingleInstance());
    Self->Mutex = Mutex;
    Self->PipeName = PipeNameFor(*Scoped);
    OutPrimary = std::move(Self);
    return Role::Primary;
}

Result<void> SingleInstance::Listen(std::function<void(std::string)> OnMessage) {
    if (Pipe) {
        return MakeError(ErrorCode::InvalidState, "already listening");
    }
    Result<std::wstring> Sid = CurrentUserSid();
    if (!Sid) {
        return std::unexpected(Sid.error());
    }
    // Protected DACL: only this user (no inherited ACEs, no Everyone/Anonymous).
    const std::wstring Sddl = L"D:P(A;;GA;;;" + *Sid + L")";
    PSECURITY_DESCRIPTOR Descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(Sddl.c_str(), SDDL_REVISION_1, &Descriptor, nullptr)) {
        return MakeError(ErrorCode::IoError, "couldn't build the pipe's security descriptor");
    }
    SECURITY_ATTRIBUTES Attributes{sizeof(Attributes), Descriptor, FALSE};
    HANDLE Handle = CreateNamedPipeW(PipeName.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
                                     PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1,
                                     16, static_cast<DWORD>(MaxMessage), 0, &Attributes);
    LocalFree(Descriptor);
    if (Handle == INVALID_HANDLE_VALUE) {
        // ERROR_ACCESS_DENIED here means the name already exists (squatted): we don't share it.
        return MakeError(ErrorCode::IoError, "CreateNamedPipe failed: " + std::to_string(GetLastError()));
    }
    Pipe = Handle;
    StopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    Listener = std::jthread([this, Callback = std::move(OnMessage)](std::stop_token Stop) mutable { Run(Stop, std::move(Callback)); });
    return {};
}

void SingleInstance::Run(std::stop_token Stop, std::function<void(std::string)> OnMessage) {
    const HANDLE PipeHandle = static_cast<HANDLE>(Pipe);
    const HANDLE Stopper = static_cast<HANDLE>(StopEvent);
    OVERLAPPED Io{};
    Io.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    while (!Stop.stop_requested()) {
        ResetEvent(Io.hEvent);
        DWORD Bytes = 0;
        DWORD Error = ConnectNamedPipe(PipeHandle, &Io) ? ERROR_PIPE_CONNECTED : GetLastError();
        if (Error == ERROR_IO_PENDING) {
            if (!WaitIo(PipeHandle, Io, Stopper, INFINITE, Bytes, Error)) {
                if (Error == ERROR_OPERATION_ABORTED) {
                    break;
                }
                DisconnectNamedPipe(PipeHandle);
                continue;
            }
            Error = ERROR_PIPE_CONNECTED;
        }
        // ERROR_NO_DATA: the client connected, wrote and is closing before we got here; its
        // message can still be read.
        if (Error != ERROR_PIPE_CONNECTED && Error != ERROR_NO_DATA) {
            DisconnectNamedPipe(PipeHandle);
            if (WaitForSingleObject(Stopper, 200) == WAIT_OBJECT_0) {
                break;
            }
            continue;
        }
        std::string Buffer(MaxMessage, '\0');
        ResetEvent(Io.hEvent);
        Bytes = 0;
        // Overlapped: the byte count comes from GetOverlappedResult, also for a synchronous completion.
        const BOOL bStarted = ReadFile(PipeHandle, Buffer.data(), static_cast<DWORD>(Buffer.size()), nullptr, &Io);
        Error = bStarted ? ERROR_SUCCESS : GetLastError();
        bool bRead = false;
        if (bStarted || Error == ERROR_IO_PENDING) {
            bRead = WaitIo(PipeHandle, Io, Stopper, 2000, Bytes, Error);
        }
        if (bRead && Bytes > 0) {
            Buffer.resize(Bytes);
            // One-byte acknowledgement: the second instance only exits once we have the message.
            ResetEvent(Io.hEvent);
            DWORD AckBytes = 0;
            DWORD AckError = 0;
            static constexpr char Ack = 'k';
            if (WriteFile(PipeHandle, &Ack, 1, nullptr, &Io) || GetLastError() == ERROR_IO_PENDING) {
                (void)WaitIo(PipeHandle, Io, Stopper, 1000, AckBytes, AckError);
            }
            // DisconnectNamedPipe would discard an unread ack: wait (bounded) for the client to
            // read it and hang up, which ends this read with ERROR_BROKEN_PIPE.
            char Drain = 0;
            ResetEvent(Io.hEvent);
            if (ReadFile(PipeHandle, &Drain, 1, nullptr, &Io) || GetLastError() == ERROR_IO_PENDING) {
                (void)WaitIo(PipeHandle, Io, Stopper, 1000, AckBytes, AckError);
            }
            OnMessage(std::move(Buffer));
        } else if (Error == ERROR_MORE_DATA) {
            YTM_LOG(LogPlatform, Warning, "Dropped an oversized message from a second instance");
        }
        DisconnectNamedPipe(PipeHandle);
    }
    CloseHandle(Io.hEvent);
}

Result<void> SingleInstance::Forward(const std::wstring& AppId, const std::string& Payload, const unsigned TimeoutMs) {
    if (Payload.size() > MaxMessage) {
        return MakeError(ErrorCode::InvalidArgument, "message too large");
    }
    Result<std::wstring> Scoped = UserScopedName(AppId);
    if (!Scoped) {
        return std::unexpected(Scoped.error());
    }
    const std::wstring Name = PipeNameFor(*Scoped);
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(TimeoutMs);
    HANDLE Handle = INVALID_HANDLE_VALUE;
    while (true) {
        // SECURITY_IDENTIFICATION: whoever serves this pipe can't act with our token.
        Handle = CreateFileW(Name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (Handle != INVALID_HANDLE_VALUE) {
            break;
        }
        const DWORD Error = GetLastError();
        if (std::chrono::steady_clock::now() >= Deadline) {
            return MakeError(ErrorCode::Timeout, "the running instance didn't answer (" + std::to_string(Error) + ")");
        }
        if (Error == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(Name.c_str(), 250);
        } else {
            Sleep(100); // the first instance is still starting up
        }
    }
    ULONG ServerPid = 0;
    DWORD ServerSession = 0;
    DWORD OurSession = 0;
    std::wstring OurPath(MAX_PATH * 4, L'\0');
    OurPath.resize(GetModuleFileNameW(nullptr, OurPath.data(), static_cast<DWORD>(OurPath.size())));
    const bool bServerOk = GetNamedPipeServerProcessId(Handle, &ServerPid) && ProcessIdToSessionId(ServerPid, &ServerSession) &&
                           ProcessIdToSessionId(GetCurrentProcessId(), &OurSession) && ServerSession == OurSession;
    const std::wstring ServerPath = bServerOk ? ImagePathOf(ServerPid) : std::wstring();
    if (!bServerOk || ServerPath.empty() ||
        CompareStringOrdinal(ServerPath.c_str(), static_cast<int>(ServerPath.size()), OurPath.c_str(), static_cast<int>(OurPath.size()), TRUE) != CSTR_EQUAL) {
        CloseHandle(Handle);
        return MakeError(ErrorCode::Forbidden, "the pipe isn't served by this app");
    }
    AllowSetForegroundWindow(ServerPid);
    DWORD Written = 0;
    const BOOL bWritten = WriteFile(Handle, Payload.data(), static_cast<DWORD>(Payload.size()), &Written, nullptr);
    if (!bWritten || Written != Payload.size()) {
        CloseHandle(Handle);
        return MakeError(ErrorCode::IoError, "couldn't write to the running instance");
    }
    // Wait (bounded) for the one-byte acknowledgement, so we don't exit before it has the message.
    const auto AckDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
    bool bAcked = false;
    while (std::chrono::steady_clock::now() < AckDeadline) {
        DWORD Available = 0;
        if (!PeekNamedPipe(Handle, nullptr, 0, nullptr, &Available, nullptr)) {
            break;
        }
        if (Available > 0) {
            char Ack = 0;
            DWORD Got = 0;
            bAcked = ReadFile(Handle, &Ack, 1, &Got, nullptr) && Got == 1 && Ack == 'k';
            break;
        }
        Sleep(10);
    }
    CloseHandle(Handle);
    if (!bAcked) {
        return MakeError(ErrorCode::Timeout, "the running instance didn't confirm the message");
    }
    return {};
}

} // namespace unsignedhx
