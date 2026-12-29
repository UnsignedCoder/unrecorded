#include "engine/Public/Mcp/McpPipeServer.h"

#include <windows.h>
#include <sddl.h>

#include <algorithm>
#include <chrono>
#include <future>
#include <thread>

#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Platform/Win/ProcessIdentity.h"

namespace unsignedhx {

namespace {
    constexpr DWORD BufferBytes = 64 * 1024;

    /** Waits for overlapped I/O or a stop event. True if the I/O completed (OutBytes set). */
    bool WaitIo(HANDLE Pipe, OVERLAPPED& Io, HANDLE StopA, HANDLE StopB, const DWORD TimeoutMs, DWORD& OutBytes, DWORD& OutError) {
        HANDLE Handles[3] = {Io.hEvent, StopA, StopB};
        const DWORD Count = StopB ? 3 : 2;
        const DWORD Wait = WaitForMultipleObjects(Count, Handles, FALSE, TimeoutMs);
        if (Wait != WAIT_OBJECT_0) {
            CancelIoEx(Pipe, &Io);
            GetOverlappedResult(Pipe, &Io, &OutBytes, TRUE);
            OutError = Wait == WAIT_TIMEOUT ? WAIT_TIMEOUT : ERROR_OPERATION_ABORTED;
            return false;
        }
        if (!GetOverlappedResult(Pipe, &Io, &OutBytes, FALSE)) {
            OutError = GetLastError();
            return false;
        }
        OutError = ERROR_SUCCESS;
        return true;
    }

    /**
     * FlushFileBuffers on a pipe blocks until the client has read everything written. Run it on
     * a helper thread and cancel it after TimeoutMs, so a client that stops reading can't keep a
     * connection thread forever.
     */
    void FlushWithTimeout(HANDLE Pipe, const DWORD TimeoutMs) {
        std::promise<void> Done;
        std::future<void> Finished = Done.get_future();
        std::thread Flusher([Pipe, &Done] {
            FlushFileBuffers(Pipe);
            Done.set_value();
        });
        if (Finished.wait_for(std::chrono::milliseconds(TimeoutMs)) != std::future_status::ready) {
            CancelSynchronousIo(static_cast<HANDLE>(Flusher.native_handle()));
        }
        Flusher.join();
    }
} // namespace

/** One connected client. The reader thread owns the handle's lifetime. */
class McpPipeServer::Connection final : public McpPipeConnection {
public:
    Connection(HANDLE InPipe, ProcessIdentity InClient, const std::uint64_t InId, HANDLE InServerStop)
        : Pipe(InPipe), Client(std::move(InClient)), Id(InId), ServerStop(InServerStop) {
        Stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        WriteEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    }
    ~Connection() override {
        if (Pipe) {
            // DisconnectNamedPipe discards whatever the client hasn't read yet, so a last line
            // (a denial with its reason) could arrive cut off under load. Wait until the client
            // has read it, but never longer than a moment: a client that stops reading can't
            // hold this thread (fixed 2026-11-28, McpService.PairingBinds… failing under load).
            if (WaitForSingleObject(ServerStop, 0) != WAIT_OBJECT_0) {
                FlushWithTimeout(Pipe, 2000);
            }
            DisconnectNamedPipe(Pipe);
            CloseHandle(Pipe);
        }
        CloseHandle(Stop);
        CloseHandle(WriteEvent);
    }
    const ProcessIdentity& GetClient() const override { return Client; }
    std::uint64_t GetId() const override { return Id; }
    bool Write(const std::string& Line) override {
        std::scoped_lock Lock(WriteMutex);
        if (bClosed.load()) {
            return false;
        }
        std::string Framed = Line;
        Framed += '\n';
        std::size_t Offset = 0;
        while (Offset < Framed.size()) {
            OVERLAPPED Io{};
            Io.hEvent = WriteEvent;
            ResetEvent(WriteEvent);
            const DWORD Chunk = static_cast<DWORD>(std::min<std::size_t>(Framed.size() - Offset, BufferBytes));
            DWORD Bytes = 0;
            DWORD Error = ERROR_SUCCESS;
            if (!WriteFile(Pipe, Framed.data() + Offset, Chunk, nullptr, &Io) && GetLastError() != ERROR_IO_PENDING) {
                Close();
                return false;
            }
            // A client that stops reading for 10 s is gone as far as we're concerned.
            if (!WaitIo(Pipe, Io, Stop, ServerStop, 10'000, Bytes, Error) || Bytes == 0) {
                Close();
                return false;
            }
            Offset += Bytes;
        }
        return true;
    }
    void Close() override {
        bClosed = true;
        SetEvent(Stop);
    }

    HANDLE Pipe = nullptr;
    HANDLE Stop = nullptr;
    std::atomic<bool> bClosed{false};

private:
    ProcessIdentity Client;
    std::uint64_t Id = 0;
    HANDLE ServerStop = nullptr;
    HANDLE WriteEvent = nullptr;
    std::mutex WriteMutex;
};

McpPipeServer::McpPipeServer(McpPipeOptions InOptions, McpPipeCallbacks InCallbacks) : Options(std::move(InOptions)), Callbacks(std::move(InCallbacks)) {}

McpPipeServer::~McpPipeServer() { Stop(); }

std::string McpPipeServer::SecurityDescriptorFor(const std::string_view UserSid) {
    // P: protected (no inherited ACEs). One allow for the user; deny network and anonymous logons;
    // Everyone gets no ACE (implicitly denied: an explicit Everyone deny would deny the owner too).
    // S: Medium mandatory label, no-write-up: Low-IL processes (sandboxes) can't open it for writing.
    return "D:P(A;;GA;;;" + std::string(UserSid) + ")(D;;GA;;;NU)(D;;GA;;;AN)S:(ML;;NW;;;ME)";
}

Result<void> McpPipeServer::Start() {
    if (bRunning.load()) {
        return MakeError(ErrorCode::InvalidState, "already running");
    }
    const ProcessIdentity Me = ProcessInfo::Self();
    PSECURITY_DESCRIPTOR Descriptor = nullptr;
    if (Me.UserSid.empty() ||
        !ConvertStringSecurityDescriptorToSecurityDescriptorW(ProcessInfo::FromUtf8(SecurityDescriptorFor(ProcessInfo::ToUtf8(Me.UserSid))).c_str(), SDDL_REVISION_1,
                                                              &Descriptor, nullptr)) {
        return MakeError(ErrorCode::IoError, "couldn't build the MCP pipe's security descriptor");
    }
    SECURITY_ATTRIBUTES Attributes{sizeof(Attributes), Descriptor, FALSE};
    const std::wstring PipeName = ProcessInfo::FromUtf8(Options.PipeName);
    HANDLE First = CreateNamedPipeW(PipeName.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
                                    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, PIPE_UNLIMITED_INSTANCES, BufferBytes,
                                    BufferBytes, 0, &Attributes);
    const DWORD Error = GetLastError();
    LocalFree(Descriptor);
    if (First == INVALID_HANDLE_VALUE) {
        if (Error == ERROR_ACCESS_DENIED || Error == ERROR_PIPE_BUSY || Error == ERROR_ALREADY_EXISTS) {
            // Security event: never fall back to another name; the shim would find the squatter.
            YTM_LOG(LogMcp, Error, "MCP pipe name is already taken by another process (error {}): possible squatting", Error);
            if (Callbacks.OnSquatDetected) {
                Callbacks.OnSquatDetected("Another program already owns the Unrecorded AI connection point. AI access stays off until it is gone.");
            }
            return MakeError(ErrorCode::InvalidState, "the MCP pipe name is already in use");
        }
        return MakeError(ErrorCode::IoError, "CreateNamedPipe failed: " + std::to_string(Error));
    }
    StopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    PendingPipe = First;
    bRunning = true;
    Listener = std::jthread([this](std::stop_token Token) { Listen(Token); });
    YTM_LOG(LogMcp, Info, "MCP pipe listening");
    return {};
}

void McpPipeServer::Stop() {
    if (!bRunning.exchange(false)) {
        return;
    }
    SetEvent(static_cast<HANDLE>(StopEvent));
    if (Listener.joinable()) {
        Listener.request_stop();
        Listener.join();
    }
    std::vector<std::jthread> Joining;
    {
        std::scoped_lock Lock(Mutex);
        for (const auto& C : Connections) {
            C->Close();
        }
        Joining = std::move(Readers);
    }
    Joining.clear(); // joins every reader
    {
        std::scoped_lock Lock(Mutex);
        Connections.clear();
    }
    CloseHandle(static_cast<HANDLE>(StopEvent));
    StopEvent = nullptr;
    YTM_LOG(LogMcp, Info, "MCP pipe closed");
}

int McpPipeServer::GetConnectionCount() const {
    std::scoped_lock Lock(Mutex);
    return static_cast<int>(Connections.size());
}

void McpPipeServer::Listen(const std::stop_token Stop) {
    const HANDLE Stopper = static_cast<HANDLE>(StopEvent);
    const ProcessIdentity Me = ProcessInfo::Self();
    PSECURITY_DESCRIPTOR Descriptor = nullptr;
    ConvertStringSecurityDescriptorToSecurityDescriptorW(ProcessInfo::FromUtf8(SecurityDescriptorFor(ProcessInfo::ToUtf8(Me.UserSid))).c_str(), SDDL_REVISION_1,
                                                          &Descriptor, nullptr);
    const std::wstring PipeName = ProcessInfo::FromUtf8(Options.PipeName);
    SECURITY_ATTRIBUTES Attributes{sizeof(Attributes), Descriptor, FALSE};
    OVERLAPPED Io{};
    Io.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::uint64_t NextId = 1;
    HANDLE Pipe = static_cast<HANDLE>(PendingPipe);
    while (!Stop.stop_requested() && Pipe != INVALID_HANDLE_VALUE && Pipe) {
        ResetEvent(Io.hEvent);
        DWORD Bytes = 0;
        DWORD Error = ConnectNamedPipe(Pipe, &Io) ? ERROR_PIPE_CONNECTED : GetLastError();
        if (Error == ERROR_IO_PENDING) {
            if (!WaitIo(Pipe, Io, Stopper, nullptr, INFINITE, Bytes, Error)) {
                if (Error == ERROR_OPERATION_ABORTED) {
                    break;
                }
                DisconnectNamedPipe(Pipe);
                continue;
            }
            Error = ERROR_PIPE_CONNECTED;
        }
        if (Error != ERROR_PIPE_CONNECTED) {
            DisconnectNamedPipe(Pipe);
            if (WaitForSingleObject(Stopper, 100) == WAIT_OBJECT_0) {
                break;
            }
            continue;
        }

        // Who is this? Same session, same user, local, and whatever AcceptClient requires.
        ULONG ClientPid = 0;
        ULONG ClientSession = 0;
        DWORD MySession = 0;
        ProcessIdToSessionId(GetCurrentProcessId(), &MySession);
        wchar_t Computer[256] = {};
        const bool bRemote = GetNamedPipeClientComputerNameW(Pipe, Computer, sizeof(Computer)) != FALSE;
        std::optional<ProcessIdentity> Client;
        if (!bRemote && GetNamedPipeClientProcessId(Pipe, &ClientPid) && GetNamedPipeClientSessionId(Pipe, &ClientSession) && ClientSession == MySession) {
            Client = ProcessInfo::Identify(ClientPid);
        }
        bool bAccept = Client && Client->SessionId == MySession && !Me.UserSid.empty() && Client->UserSid == Me.UserSid;
        {
            std::scoped_lock Lock(Mutex);
            bAccept = bAccept && static_cast<int>(Connections.size()) < Options.MaxConnections;
        }
        if (bAccept && Callbacks.AcceptClient) {
            bAccept = Callbacks.AcceptClient(*Client);
        }
        // Create the next instance before handing this one over, so the name is never free for a squatter.
        HANDLE Next = CreateNamedPipeW(PipeName.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                       PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, PIPE_UNLIMITED_INSTANCES,
                                       BufferBytes, BufferBytes, 0, &Attributes);
        if (!bAccept) {
            YTM_LOG(LogMcp, Warning, "Refused an MCP pipe client ({})", bRemote ? "remote" : "identity or limit");
            DisconnectNamedPipe(Pipe);
            CloseHandle(Pipe);
        } else {
            auto Conn = std::make_shared<Connection>(Pipe, *Client, NextId++, Stopper);
            std::scoped_lock Lock(Mutex);
            Connections.push_back(Conn);
            Readers.emplace_back([this, Conn](std::stop_token) { Serve(Conn); });
        }
        Pipe = Next;
        if (Pipe == INVALID_HANDLE_VALUE) {
            YTM_LOG(LogMcp, Error, "Couldn't create the next MCP pipe instance ({})", GetLastError());
            break;
        }
    }
    if (Pipe && Pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(Pipe);
    }
    PendingPipe = nullptr;
    CloseHandle(Io.hEvent);
    LocalFree(Descriptor);
}

void McpPipeServer::Serve(std::shared_ptr<Connection> Conn) {
    if (Callbacks.OnConnected) {
        Callbacks.OnConnected(Conn);
    }
    OVERLAPPED Io{};
    Io.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::string Pending;
    std::string Chunk(BufferBytes, '\0');
    while (!Conn->bClosed.load()) {
        ResetEvent(Io.hEvent);
        DWORD Bytes = 0;
        DWORD Error = ERROR_SUCCESS;
        if (!ReadFile(Conn->Pipe, Chunk.data(), static_cast<DWORD>(Chunk.size()), nullptr, &Io) && GetLastError() != ERROR_IO_PENDING) {
            break;
        }
        if (!WaitIo(Conn->Pipe, Io, Conn->Stop, static_cast<HANDLE>(StopEvent), INFINITE, Bytes, Error) || Bytes == 0) {
            break;
        }
        Pending.append(Chunk.data(), Bytes);
        std::size_t Start = 0;
        for (std::size_t Nl = Pending.find('\n'); Nl != std::string::npos; Nl = Pending.find('\n', Start)) {
            std::string Line = Pending.substr(Start, Nl - Start);
            if (!Line.empty() && Line.back() == '\r') {
                Line.pop_back();
            }
            Start = Nl + 1;
            if (!Line.empty() && Callbacks.OnLine) {
                Callbacks.OnLine(Conn, std::move(Line));
            }
        }
        Pending.erase(0, Start);
        if (Pending.size() > Options.MaxLineBytes) {
            YTM_LOG(LogMcp, Warning, "MCP client sent an oversize line; disconnected");
            break;
        }
    }
    CloseHandle(Io.hEvent);
    Conn->Close();
    if (Callbacks.OnClosed) {
        Callbacks.OnClosed(Conn);
    }
    {
        std::scoped_lock Lock(Mutex);
        std::erase(Connections, Conn);
    }
}

} // namespace unsignedhx
