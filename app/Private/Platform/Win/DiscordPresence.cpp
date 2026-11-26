#include "app/Public/Platform/Win/DiscordPresence.h"

#include <windows.h>

#include <QFileInfo>

#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    /** Minimum gap between two SET_ACTIVITY frames. */
    constexpr auto SendGap = std::chrono::seconds(4);
    /** Gap between connection attempts while Discord isn't running. */
    constexpr auto RetryGap = std::chrono::seconds(15);

    /** Image file name of the pipe's server process (logs only). */
    QString ServerImageName(HANDLE Pipe) {
        ULONG Pid = 0;
        if (!GetNamedPipeServerProcessId(Pipe, &Pid)) {
            return {};
        }
        HANDLE Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, Pid);
        if (!Process) {
            return {};
        }
        wchar_t Path[MAX_PATH * 2]{};
        DWORD Size = static_cast<DWORD>(std::size(Path));
        const BOOL bOk = QueryFullProcessImageNameW(Process, 0, Path, &Size);
        CloseHandle(Process);
        return bOk ? QFileInfo(QString::fromWCharArray(Path, static_cast<qsizetype>(Size))).fileName() : QString();
    }

    /** True if the pipe's server runs in our logon session. */
    bool SameSession(HANDLE Pipe) {
        ULONG ServerSession = 0;
        DWORD OurSession = 0;
        return GetNamedPipeServerSessionId(Pipe, &ServerSession) && ProcessIdToSessionId(GetCurrentProcessId(), &OurSession) && ServerSession == OurSession;
    }
} // namespace

DiscordPresence::DiscordPresence(std::function<void(Status)> InStatusChanged) : StatusChanged(std::move(InStatusChanged)) {
    Worker = std::jthread([this](std::stop_token Stop) { Run(Stop); });
}

DiscordPresence::~DiscordPresence() {
    Worker.request_stop();
    Wake.notify_all();
    if (Worker.joinable()) {
        Worker.join();
    }
}

void DiscordPresence::Configure(const bool bInEnabled, const QString& InClientId) {
    const QString Id = DiscordFrame::IsValidClientId(InClientId) ? InClientId : QString();
    {
        std::scoped_lock Guard(Lock);
        if (bEnabled == bInEnabled && ClientId == Id) {
            return;
        }
        bEnabled = bInEnabled;
        ClientId = Id;
        ++ConfigGeneration;
        bDirty = true;
    }
    Wake.notify_all();
}

void DiscordPresence::SetActivity(const std::optional<DiscordActivity>& Activity) {
    {
        std::scoped_lock Guard(Lock);
        if (Wanted == Activity) {
            return;
        }
        Wanted = Activity;
        bDirty = true;
    }
    Wake.notify_all();
}

void DiscordPresence::Report(const Status NewStatus) {
    if (NewStatus == LastStatus) {
        return;
    }
    LastStatus = NewStatus;
    if (StatusChanged) {
        StatusChanged(NewStatus);
    }
}

bool DiscordPresence::Write(const DiscordFrame::Opcode Code, const QByteArray& Json) {
    if (!Pipe) {
        return false;
    }
    const QByteArray Frame = DiscordFrame::Encode(Code, Json);
    DWORD Written = 0;
    if (!WriteFile(static_cast<HANDLE>(Pipe), Frame.constData(), static_cast<DWORD>(Frame.size()), &Written, nullptr) || Written != static_cast<DWORD>(Frame.size())) {
        Disconnect(false);
        return false;
    }
    return true;
}

std::optional<std::pair<DiscordFrame::Opcode, QByteArray>> DiscordPresence::Read(const unsigned TimeoutMs) {
    if (!Pipe) {
        return std::nullopt;
    }
    const HANDLE Handle = static_cast<HANDLE>(Pipe);
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(TimeoutMs);
    // Byte-mode pipe, blocking handle: poll with PeekNamedPipe so a silent server can't hang us.
    auto WaitFor = [&](DWORD Needed) {
        while (true) {
            DWORD Available = 0;
            if (!PeekNamedPipe(Handle, nullptr, 0, nullptr, &Available, nullptr)) {
                return false;
            }
            if (Available >= Needed) {
                return true;
            }
            if (std::chrono::steady_clock::now() >= Deadline) {
                return false;
            }
            Sleep(20);
        }
    };
    auto ReadExactly = [&](char* Out, DWORD Count) {
        DWORD Done = 0;
        while (Done < Count) {
            if (!WaitFor(1)) {
                return false;
            }
            DWORD Got = 0;
            if (!ReadFile(Handle, Out + Done, Count - Done, &Got, nullptr) || Got == 0) {
                return false;
            }
            Done += Got;
        }
        return true;
    };
    QByteArray Header(DiscordFrame::HeaderSize, '\0');
    if (!ReadExactly(Header.data(), DiscordFrame::HeaderSize)) {
        return std::nullopt;
    }
    DiscordFrame::Opcode Code = DiscordFrame::Opcode::Frame;
    std::uint32_t Length = 0;
    if (!DiscordFrame::DecodeHeader(Header, Code, Length)) {
        Disconnect(false); // out of sync or hostile: drop the connection
        return std::nullopt;
    }
    QByteArray Payload(static_cast<qsizetype>(Length), '\0');
    if (Length > 0 && !ReadExactly(Payload.data(), Length)) {
        Disconnect(false);
        return std::nullopt;
    }
    return std::make_pair(Code, Payload);
}

bool DiscordPresence::Connect(const QString& Id) {
    for (int N = 0; N < 10; ++N) {
        const std::wstring Name = L"\\\\.\\pipe\\discord-ipc-" + std::to_wstring(N);
        HANDLE Handle = CreateFileW(Name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (Handle == INVALID_HANDLE_VALUE) {
            continue;
        }
        if (!SameSession(Handle)) {
            YTM_LOG(LogPlatform, Warning, "Discord pipe {} is served from another session: skipped", N);
            CloseHandle(Handle);
            continue;
        }
        Pipe = Handle;
        YTM_LOG(LogPlatform, Info, "Discord pipe {} served by {}", N, ServerImageName(Handle).toStdString());
        if (!Write(DiscordFrame::Opcode::Handshake, DiscordFrame::HandshakeJson(Id))) {
            continue;
        }
        const auto Reply = Read(3000);
        if (Reply && Reply->first == DiscordFrame::Opcode::Frame) {
            return true; // READY
        }
        YTM_LOG(LogPlatform, Warning, "Discord refused the handshake (check the client id)");
        Disconnect(false);
        return false;
    }
    return false;
}

void DiscordPresence::Disconnect(const bool bClear) {
    if (!Pipe) {
        return;
    }
    if (bClear) {
        (void)Write(DiscordFrame::Opcode::Frame, DiscordFrame::SetActivityJson(GetCurrentProcessId(), std::nullopt, QStringLiteral("clear")));
    }
    if (Pipe) {
        CloseHandle(static_cast<HANDLE>(Pipe));
        Pipe = nullptr;
    }
}

void DiscordPresence::Run(std::stop_token Stop) {
    int ConnectedGeneration = -1;
    auto LastAttempt = std::chrono::steady_clock::now() - RetryGap;
    auto LastSend = std::chrono::steady_clock::now() - SendGap;
    int Nonce = 0;
    // Set when a pending change can't be handled yet (throttled, Discord not running): the
    // worker then wakes once a second instead of spinning on bDirty.
    bool bHold = false;
    int SeenGeneration = -1;
    while (!Stop.stop_requested()) {
        bool bWantOn = false;
        QString Id;
        int Generation = 0;
        std::optional<DiscordActivity> Activity;
        bool bSend = false;
        {
            std::unique_lock Guard(Lock);
            Wake.wait_for(Guard, Stop, std::chrono::seconds(1), [&] { return (bDirty && !bHold) || ConfigGeneration != SeenGeneration; });
            bHold = false;
            SeenGeneration = ConfigGeneration;
            if (Stop.stop_requested()) {
                break;
            }
            bWantOn = bEnabled && !ClientId.isEmpty();
            Id = ClientId;
            Generation = ConfigGeneration;
            Activity = Wanted;
            bSend = bDirty;
        }
        if (!bWantOn) {
            {
                std::scoped_lock Guard(Lock);
                bDirty = false; // nothing to send while off; SetActivity marks it again
            }
            Disconnect(true);
            ConnectedGeneration = -1;
            Report(bEnabled ? Status::NeedsClientId : Status::Off);
            continue;
        }
        if (Pipe && Generation != ConnectedGeneration) {
            Disconnect(true); // new client id
        }
        const auto Now = std::chrono::steady_clock::now();
        if (!Pipe) {
            if (Now - LastAttempt < RetryGap && ConnectedGeneration == Generation) {
                bHold = true;
                continue;
            }
            LastAttempt = Now;
            ConnectedGeneration = Generation;
            if (!Connect(Id)) {
                Report(Status::NotRunning);
                bHold = true;
                continue;
            }
            Report(Status::Connected);
            bSend = true;
        }
        // Drain replies (and Discord's own events) so the pipe never fills; act on none of them.
        while (Pipe) {
            DWORD Available = 0;
            if (!PeekNamedPipe(static_cast<HANDLE>(Pipe), nullptr, 0, nullptr, &Available, nullptr)) {
                Disconnect(false);
                break;
            }
            if (Available < DiscordFrame::HeaderSize) {
                break;
            }
            const auto Frame = Read(500);
            if (Frame && Frame->first == DiscordFrame::Opcode::Ping) {
                (void)Write(DiscordFrame::Opcode::Pong, Frame->second);
            } else if (Frame && Frame->first == DiscordFrame::Opcode::Close) {
                Disconnect(false);
            }
        }
        if (!Pipe) {
            Report(Status::NotRunning);
            continue;
        }
        if (!bSend || Now - LastSend < SendGap) {
            bHold = bSend; // bDirty stays set: sent once the gap has passed
            continue;
        }
        {
            std::scoped_lock Guard(Lock);
            bDirty = false;
            Activity = Wanted;
        }
        LastSend = Now;
        if (!Write(DiscordFrame::Opcode::Frame, DiscordFrame::SetActivityJson(GetCurrentProcessId(), Activity, QString::number(++Nonce)))) {
            Report(Status::NotRunning);
            std::scoped_lock Guard(Lock);
            bDirty = true; // resend after reconnecting
        }
    }
    Disconnect(true);
}

} // namespace unsignedhx
