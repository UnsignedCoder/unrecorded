#include "app/Public/Platform/Win/DiscordPresence.h"

#include <windows.h>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>

#include <algorithm>
#include <vector>

#include <QFileInfo>

#include "engine/Public/Core/LogCategories.h"

namespace unsignedhx {

namespace {
    /** Minimum gap between two SET_ACTIVITY frames. */
    constexpr auto SendGap = std::chrono::seconds(4);
    /** Gap between connection attempts while Discord isn't running. */
    constexpr auto RetryGap = std::chrono::seconds(15);

    /** Longest image path we read (the Windows long-path limit). */
    constexpr DWORD MaxImagePath = 32768;
    /** How many refused processes are remembered (oldest dropped first). */
    constexpr std::size_t MaxRefused = 16;
    /** Longest signer name that goes into the log (it's data from a certificate). */
    constexpr qsizetype MaxLoggedSigner = 64;

    /** Process id of the pipe's server, or 0. */
    ULONG ServerProcessId(HANDLE Pipe) {
        ULONG Pid = 0;
        return GetNamedPipeServerProcessId(Pipe, &Pid) ? Pid : 0;
    }

    /** Creation time of the process (FILETIME as a number), 0 if it can't be read. With the id it names one process. */
    std::uint64_t ProcessStartTime(HANDLE Process) {
        FILETIME Created{};
        FILETIME Exited{};
        FILETIME Kernel{};
        FILETIME User{};
        if (!GetProcessTimes(Process, &Created, &Exited, &Kernel, &User)) {
            return 0;
        }
        return (static_cast<std::uint64_t>(Created.dwHighDateTime) << 32) | Created.dwLowDateTime;
    }

    /** True if the pipe's server, and the process behind it, run in our logon session. */
    bool SameSession(HANDLE Pipe, ULONG Pid) {
        ULONG ServerSession = 0;
        DWORD ProcessSession = 0;
        DWORD OurSession = 0;
        if (!GetNamedPipeServerSessionId(Pipe, &ServerSession) || !ProcessIdToSessionId(GetCurrentProcessId(), &OurSession)) {
            return false;
        }
        return ServerSession == OurSession && ProcessIdToSessionId(Pid, &ProcessSession) && ProcessSession == OurSession;
    }

    /** Maps a WinVerifyTrust result to our verdict. */
    DiscordSignature ToSignature(const LONG Verdict) {
        switch (Verdict) {
        case ERROR_SUCCESS:
            return DiscordSignature::Valid;
        case CRYPT_E_REVOCATION_OFFLINE:
        case CERT_E_REVOCATION_FAILURE:
            return DiscordSignature::RevocationUnknown;
        case CRYPT_E_REVOKED:
        case CERT_E_REVOKED:
            return DiscordSignature::Revoked;
        case TRUST_E_NOSIGNATURE:
        case TRUST_E_SUBJECT_FORM_UNKNOWN:
        case TRUST_E_PROVIDER_UNKNOWN:
            return DiscordSignature::Unsigned;
        default:
            return DiscordSignature::Invalid;
        }
    }

    /**
     * Authenticode check of Path: WINTRUST_ACTION_GENERIC_VERIFY_V2, no UI, whole-chain
     * revocation from cached data only (WTD_CACHE_ONLY_URL_RETRIEVAL: never the network), then
     * the leaf signer's organisation (only when the signature verified).
     */
    void ReadSignature(const wchar_t* Path, DiscordServerIdentity& Out) {
        WINTRUST_FILE_INFO FileInfo{sizeof(WINTRUST_FILE_INFO)};
        FileInfo.pcwszFilePath = Path;
        WINTRUST_DATA Trust{sizeof(WINTRUST_DATA)};
        Trust.dwUIChoice = WTD_UI_NONE;
        Trust.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
        Trust.dwUnionChoice = WTD_CHOICE_FILE;
        Trust.pFile = &FileInfo;
        Trust.dwStateAction = WTD_STATEACTION_VERIFY;
        Trust.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT;
        GUID Action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
        Out.Signature = ToSignature(WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &Action, &Trust));
        if (Out.Signature == DiscordSignature::Valid || Out.Signature == DiscordSignature::RevocationUnknown) {
            if (CRYPT_PROVIDER_DATA* Provider = WTHelperProvDataFromStateData(Trust.hWVTStateData)) {
                if (CRYPT_PROVIDER_SGNR* Signer = WTHelperGetProvSignerFromChain(Provider, 0, FALSE, 0); Signer && Signer->csCertChain > 0) {
                    if (CRYPT_PROVIDER_CERT* Leaf = WTHelperGetProvCertFromChain(Signer, 0); Leaf && Leaf->pCert) {
                        wchar_t Name[256] = {};
                        CertGetNameStringW(Leaf->pCert, CERT_NAME_ATTR_TYPE, 0, const_cast<char*>(szOID_ORGANIZATION_NAME), Name, static_cast<DWORD>(std::size(Name)));
                        Out.SignerOrganization = QString::fromWCharArray(Name);
                    }
                }
            }
        }
        Trust.dwStateAction = WTD_STATEACTION_CLOSE;
        WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &Action, &Trust);
    }

    /** Short name of a verdict for the log. */
    const char* SignatureName(const DiscordSignature Signature) {
        switch (Signature) {
        case DiscordSignature::Unsigned:
            return "unsigned";
        case DiscordSignature::Invalid:
            return "invalid";
        case DiscordSignature::Revoked:
            return "revoked";
        case DiscordSignature::RevocationUnknown:
            return "valid (revocation unknown)";
        case DiscordSignature::Valid:
            return "valid";
        }
        return "?";
    }
} // namespace

DiscordPresence::DiscordPresence(std::function<void(Status)> InStatusChanged, DiscordPresenceOptions InOptions)
    : Options(std::move(InOptions)), StatusChanged(std::move(InStatusChanged)) {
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

DiscordServerIdentity DiscordPresence::IdentifyServer(void* Pipe) {
    DiscordServerIdentity Out;
    const HANDLE Handle = static_cast<HANDLE>(Pipe);
    const ULONG Pid = ServerProcessId(Handle);
    if (Pid == 0) {
        return Out;
    }
    Out.ProcessId = Pid;
    Out.bSameSession = SameSession(Handle, Pid);
    HANDLE Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, Pid);
    if (!Process) {
        return Out;
    }
    std::vector<wchar_t> Path(MaxImagePath, L'\0');
    DWORD Size = MaxImagePath;
    const BOOL bOk = QueryFullProcessImageNameW(Process, 0, Path.data(), &Size);
    CloseHandle(Process);
    if (!bOk || Size == 0) {
        return Out;
    }
    Out.ImageName = QFileInfo(QString::fromWCharArray(Path.data(), static_cast<qsizetype>(Size))).fileName();
    ReadSignature(Path.data(), Out);
    return Out;
}

bool DiscordPresence::AdmitServer(void* Handle, const int N) {
    if (Options.VerifyServer) {
        return Options.VerifyServer(Handle);
    }
    // One process is hashed and logged once: a squatter would otherwise cost a full image hash
    // (and a log line) on every 15 s retry.
    const ULONG Pid = ServerProcessId(static_cast<HANDLE>(Handle));
    std::uint64_t Started = 0;
    if (HANDLE Process = Pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, Pid) : nullptr) {
        Started = ProcessStartTime(Process);
        CloseHandle(Process);
    }
    const std::pair<std::uint32_t, std::uint64_t> Key{Pid, Started};
    if (Pid != 0 && Started != 0 && std::ranges::find(Refused, Key) != Refused.end()) {
        return false;
    }
    const DiscordServerIdentity Server = IdentifyServer(Handle);
    if (DiscordFrame::IsTrustedServer(Server)) {
        YTM_LOG(LogPlatform, Info, "Discord pipe {} served by {} (signed by {})", N, Server.ImageName.toStdString(), Server.SignerOrganization.toStdString());
        return true;
    }
    if (Refused.size() >= MaxRefused) {
        Refused.erase(Refused.begin());
    }
    Refused.push_back(Key);
    if (!Server.bSameSession) {
        YTM_LOG(LogPlatform, Warning, "Discord pipe {} is served from another session: nothing sent", N);
    } else {
        YTM_LOG(LogPlatform, Warning, "Discord pipe {} served by {} (signature {}, signer \"{}\") is not Discord: nothing sent", N,
                Server.ImageName.isEmpty() ? std::string("(unknown)") : Server.ImageName.toStdString(), SignatureName(Server.Signature),
                Server.SignerOrganization.left(MaxLoggedSigner).toStdString());
    }
    return false;
}

bool DiscordPresence::Connect(const QString& Id) {
    for (int N = 0; N < 10; ++N) {
        const std::wstring Name = Options.PipeBaseName + std::to_wstring(N);
        HANDLE Handle = CreateFileW(Name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (Handle == INVALID_HANDLE_VALUE) {
            continue;
        }
        // M9-06: nothing, not even the handshake, goes to a server we haven't verified.
        if (!AdmitServer(Handle, N)) {
            CloseHandle(Handle);
            continue;
        }
        Pipe = Handle;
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
        if (!Write(DiscordFrame::Opcode::Frame, DiscordFrame::SetActivityJson(GetCurrentProcessId(), Activity, QString::number(++Nonce), DiscordFrame::IsBuiltInClientId(Id)))) {
            Report(Status::NotRunning);
            std::scoped_lock Guard(Lock);
            bDirty = true; // resend after reconnecting
        }
    }
    Disconnect(true);
}

} // namespace unsignedhx
