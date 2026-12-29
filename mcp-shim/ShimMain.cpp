// unrecorded-mcp.exe: the stdio MCP shim (plan 13.3, ADR-0013, ADR-0114).
//
// An MCP client (Claude Desktop, Claude Code, ...) starts this program and talks MCP over its
// stdin/stdout. The shim connects to the running Unrecorded app over a named pipe, verifies that
// the process serving the pipe is the real app (PID, image, session, user, Authenticode signer)
// before sending a single byte, does the pairing hello, then relays bytes both ways.
//
// It never starts the app, never loads DLLs from its folder or the current directory, and is
// built with the static CRT and without the engine library or Qt.

#include <windows.h>
#include <dpapi.h>
#include <fcntl.h>
#include <io.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/Public/Platform/Win/ProcessIdentity.h"
#include "engine/Public/Platform/Win/ShimPipe.h"

#if defined(UNRECORDED_MCP_ALLOW_UNSIGNED_DEV) && defined(YTM_RELEASE_BUILD_FLAG)
#error "The unsigned-dev signer exception must never be compiled into a release build"
#endif

#pragma comment(lib, "crypt32.lib")

using namespace unsignedhx;

namespace {
    constexpr const char* ShimVersion = "1.0.0";
    constexpr DWORD PairingWaitMs = 135'000; // the app's pairing prompt times out at 120 s

    /** Process mitigations first, before anything can load a DLL (no CWD, no app folder, no PATH). */
    void Harden() {
        SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
        SetDllDirectoryW(L"");
        HeapSetInformation(nullptr, HeapEnableTerminationOnCorruption, nullptr, 0);
        PROCESS_MITIGATION_IMAGE_LOAD_POLICY ImageLoad{};
        ImageLoad.NoRemoteImages = 1;
        ImageLoad.NoLowMandatoryLabelImages = 1;
        ImageLoad.PreferSystem32Images = 1;
        SetProcessMitigationPolicy(ProcessImageLoadPolicy, &ImageLoad, sizeof(ImageLoad));
        PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY ExtensionPoints{};
        ExtensionPoints.DisableExtensionPoints = 1;
        SetProcessMitigationPolicy(ProcessExtensionPointDisablePolicy, &ExtensionPoints, sizeof(ExtensionPoints));
        PROCESS_MITIGATION_DYNAMIC_CODE_POLICY DynamicCode{};
        DynamicCode.ProhibitDynamicCode = 1;
        SetProcessMitigationPolicy(ProcessDynamicCodePolicy, &DynamicCode, sizeof(DynamicCode));
        PROCESS_MITIGATION_BINARY_SIGNATURE_POLICY Signature{};
        Signature.MicrosoftSignedOnly = 1; // only system DLLs ever load into the shim
        SetProcessMitigationPolicy(ProcessSignaturePolicy, &Signature, sizeof(Signature));
        PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY Handles{};
        Handles.RaiseExceptionOnInvalidHandleReference = 1;
        Handles.HandleExceptionsPermanentlyEnabled = 1;
        SetProcessMitigationPolicy(ProcessStrictHandleCheckPolicy, &Handles, sizeof(Handles));
    }

    std::wstring Env(const wchar_t* Name) {
        wchar_t Buffer[32768];
        const DWORD N = GetEnvironmentVariableW(Name, Buffer, 32768);
        return (N > 0 && N < 32768) ? std::wstring(Buffer, N) : std::wstring{};
    }

    void Stderr(const std::string& Text) {
        const std::string Line = "unrecorded-mcp: " + Text + "\n";
        DWORD Written = 0;
        WriteFile(GetStdHandle(STD_ERROR_HANDLE), Line.data(), static_cast<DWORD>(Line.size()), &Written, nullptr);
    }

    bool WriteAll(HANDLE Out, const char* Data, std::size_t Size) {
        while (Size > 0) {
            DWORD Written = 0;
            if (!WriteFile(Out, Data, static_cast<DWORD>(std::min<std::size_t>(Size, 1 << 20)), &Written, nullptr) || Written == 0) {
                return false;
            }
            Data += Written;
            Size -= Written;
        }
        return true;
    }

    /**
     * The app isn't reachable (not running, MCP off, or verification failed): answer the client's
     * requests with a clear JSON-RPC error instead of hanging, then exit. Never starts the app.
     */
    [[noreturn]] void FailMcp(const std::string& Message) {
        Stderr(Message);
        HANDLE In = GetStdHandle(STD_INPUT_HANDLE);
        HANDLE Out = GetStdHandle(STD_OUTPUT_HANDLE);
        std::string Buffer;
        char Chunk[4096];
        const DWORD Deadline = GetTickCount() + 15'000;
        while (GetTickCount() < Deadline && Buffer.size() < ShimProtocol::MaxLineBytes) {
            DWORD Read = 0;
            if (!ReadFile(In, Chunk, sizeof(Chunk), &Read, nullptr) || Read == 0) {
                break;
            }
            Buffer.append(Chunk, Read);
            std::size_t Nl = 0;
            bool bAnswered = false;
            while ((Nl = Buffer.find('\n')) != std::string::npos) {
                const nlohmann::json Msg = nlohmann::json::parse(Buffer.substr(0, Nl), nullptr, false);
                Buffer.erase(0, Nl + 1);
                if (Msg.is_object() && Msg.contains("id") && Msg.contains("method") && (Msg["id"].is_string() || Msg["id"].is_number_integer())) {
                    const std::string Reply = nlohmann::json{{"jsonrpc", "2.0"}, {"id", Msg["id"]}, {"error", {{"code", -32000}, {"message", Message}}}}.dump(
                                                  -1, ' ', false, nlohmann::json::error_handler_t::replace) + "\n";
                    WriteAll(Out, Reply.data(), Reply.size());
                    bAnswered = true;
                }
            }
            if (bAnswered) {
                break;
            }
        }
        ExitProcess(2);
    }

    /** `<LOCALAPPDATA>\Unrecorded\mcp-shim` (or under YTM_DESKTOP_HOME), created if needed. */
    std::wstring CredentialDir() {
        const std::wstring Home = Env(L"YTM_DESKTOP_HOME");
        std::wstring Base = Home.empty() ? Env(L"LOCALAPPDATA") + L"\\Unrecorded" : Home + L"\\local"; // Paths::GetLocalDir()
        std::wstring Dir = Base + L"\\mcp-shim";
        // Create each level; the DACL is inherited from the user profile.
        for (std::size_t Pos = Dir.find(L'\\', 3); Pos != std::wstring::npos; Pos = Dir.find(L'\\', Pos + 1)) {
            CreateDirectoryW(Dir.substr(0, Pos).c_str(), nullptr);
        }
        CreateDirectoryW(Dir.c_str(), nullptr);
        return Dir;
    }

    const DATA_BLOB Entropy() {
        static const char Salt[] = "Unrecorded MCP pairing v1";
        return DATA_BLOB{static_cast<DWORD>(sizeof(Salt) - 1), reinterpret_cast<BYTE*>(const_cast<char*>(Salt))};
    }

    std::string LoadCredential(const std::wstring& File) {
        HANDLE H = CreateFileW(File.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (H == INVALID_HANDLE_VALUE) {
            return {};
        }
        std::vector<BYTE> Bytes(4096);
        DWORD Read = 0;
        ReadFile(H, Bytes.data(), static_cast<DWORD>(Bytes.size()), &Read, nullptr);
        CloseHandle(H);
        DATA_BLOB In{Read, Bytes.data()};
        DATA_BLOB Salt = Entropy();
        DATA_BLOB Out{};
        if (!CryptUnprotectData(&In, nullptr, &Salt, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &Out)) {
            return {};
        }
        std::string Credential(reinterpret_cast<const char*>(Out.pbData), Out.cbData);
        SecureZeroMemory(Out.pbData, Out.cbData);
        LocalFree(Out.pbData);
        return ShimProtocol::IsCredential(Credential) ? Credential : std::string{};
    }

    void StoreCredential(const std::wstring& File, const std::string& Credential) {
        DATA_BLOB In{static_cast<DWORD>(Credential.size()), reinterpret_cast<BYTE*>(const_cast<char*>(Credential.data()))};
        DATA_BLOB Salt = Entropy();
        DATA_BLOB Out{};
        if (!CryptProtectData(&In, L"Unrecorded MCP pairing", &Salt, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &Out)) {
            Stderr("couldn't protect the pairing credential; you'll be asked to pair again next time");
            return;
        }
        // Link-safe like the engine's SafeFs (ADR-0141), without linking it: refuse a linked folder,
        // unlink (never follow) whatever holds the temp name, create it fresh, rename by handle.
        const DWORD DirAttributes = GetFileAttributesW(ProcessInfo::Directory(File).c_str());
        if (DirAttributes == INVALID_FILE_ATTRIBUTES || (DirAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            Stderr("the pairing folder is missing or is a link; the credential was not saved");
            LocalFree(Out.pbData);
            return;
        }
        const std::wstring Temp = File + L".tmp";
        DeleteFileW(Temp.c_str());
        HANDLE H = CreateFileW(Temp.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (H != INVALID_HANDLE_VALUE) {
            DWORD Written = 0;
            WriteFile(H, Out.pbData, Out.cbData, &Written, nullptr);
            FlushFileBuffers(H);
            std::vector<BYTE> Info(sizeof(FILE_RENAME_INFO) + File.size() * sizeof(wchar_t));
            auto* Rename = reinterpret_cast<FILE_RENAME_INFO*>(Info.data());
            Rename->ReplaceIfExists = TRUE;
            Rename->FileNameLength = static_cast<DWORD>(File.size() * sizeof(wchar_t));
            std::memcpy(Rename->FileName, File.c_str(), File.size() * sizeof(wchar_t));
            if (!SetFileInformationByHandle(H, FileRenameInfo, Rename, static_cast<DWORD>(Info.size()))) {
                Stderr("couldn't save the pairing credential; you'll be asked to pair again next time");
            }
            CloseHandle(H);
            DeleteFileW(Temp.c_str()); // only if the rename failed
        }
        LocalFree(Out.pbData);
    }

    /** Overlapped read/write on the pipe with a timeout. */
    bool PipeIo(HANDLE Pipe, bool bWrite, void* Data, DWORD Size, DWORD& OutBytes, DWORD TimeoutMs) {
        OVERLAPPED Io{};
        Io.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        BOOL bOk = bWrite ? WriteFile(Pipe, Data, Size, nullptr, &Io) : ReadFile(Pipe, Data, Size, nullptr, &Io);
        if (!bOk && GetLastError() != ERROR_IO_PENDING) {
            CloseHandle(Io.hEvent);
            return false;
        }
        if (WaitForSingleObject(Io.hEvent, TimeoutMs) != WAIT_OBJECT_0) {
            CancelIoEx(Pipe, &Io);
            GetOverlappedResult(Pipe, &Io, &OutBytes, TRUE);
            CloseHandle(Io.hEvent);
            return false;
        }
        bOk = GetOverlappedResult(Pipe, &Io, &OutBytes, FALSE);
        CloseHandle(Io.hEvent);
        return bOk && OutBytes > 0;
    }

    /** Reads one line (the reply) from the pipe; Extra keeps what came after it. */
    bool ReadLine(HANDLE Pipe, std::string& OutLine, std::string& Extra, DWORD TimeoutMs) {
        char Chunk[4096];
        const DWORD Deadline = GetTickCount() + TimeoutMs;
        while (Extra.find('\n') == std::string::npos) {
            const DWORD Now = GetTickCount();
            if (Now >= Deadline || Extra.size() > ShimProtocol::MaxHandshakeBytes) {
                return false;
            }
            DWORD Bytes = 0;
            if (!PipeIo(Pipe, false, Chunk, sizeof(Chunk), Bytes, Deadline - Now)) {
                return false;
            }
            Extra.append(Chunk, Bytes);
        }
        const std::size_t Nl = Extra.find('\n');
        OutLine = Extra.substr(0, Nl);
        Extra.erase(0, Nl + 1);
        return true;
    }

    /** Is the process serving the pipe the real app? Checked before we send anything. */
    void VerifyServer(HANDLE Pipe, const ProcessIdentity& Me) {
        ULONG ServerPid = 0;
        if (!GetNamedPipeServerProcessId(Pipe, &ServerPid)) {
            FailMcp("couldn't identify the program serving the Unrecorded pipe; refusing to connect");
        }
        const std::optional<ProcessIdentity> Server = ProcessInfo::Identify(ServerPid);
        if (!Server || Server->SessionId != Me.SessionId || Server->UserSid.empty() || Server->UserSid != Me.UserSid) {
            FailMcp("the Unrecorded pipe is served by a process of another session or user; refusing to connect");
        }
        std::wstring Expected = ProcessInfo::Directory(Me.ImagePath) + L"\\" + ShimProtocol::AppImageName;
#if defined(UNRECORDED_MCP_ALLOW_UNSIGNED_DEV)
        // Development builds only (compiled out of release): integration tests serve the pipe from a
        // test executable, named here. A release shim has no such override.
        if (const std::wstring Override = Env(L"UNRECORDED_MCP_DEV_SERVER_IMAGE"); !Override.empty()) {
            Expected = Override;
            Stderr("development build: expecting the pipe server image named by UNRECORDED_MCP_DEV_SERVER_IMAGE");
        }
#endif
        if (!ProcessInfo::SamePath(Server->ImagePath, Expected)) {
            FailMcp("the Unrecorded pipe is served by an unexpected program (" + ProcessInfo::ToUtf8(Server->ImagePath) + "); refusing to connect");
        }
        const SignerInfo ShimSigner = ProcessInfo::VerifySigner(Me.ImagePath);
        const SignerInfo ServerSigner = ProcessInfo::VerifySigner(Server->ImagePath);
#if defined(UNRECORDED_MCP_ALLOW_UNSIGNED_DEV)
        constexpr bool bAllowUnsignedDev = true;
#else
        constexpr bool bAllowUnsignedDev = false;
#endif
        switch (ShimProtocol::CheckSigners(ShimSigner.bVerified, ShimSigner.Thumbprint, ServerSigner.bVerified, ServerSigner.Thumbprint, bAllowUnsignedDev)) {
        case ShimProtocol::SignerVerdict::Accept: return;
        case ShimProtocol::SignerVerdict::AcceptUnsignedDev:
            Stderr("development build: neither the shim nor the app is signed; signer check relaxed (never in release builds)");
            return;
        case ShimProtocol::SignerVerdict::Reject:
            FailMcp("the program serving the Unrecorded pipe isn't signed by the same publisher as this shim; refusing to connect");
        }
    }
} // namespace

int wmain() {
    Harden();
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);

    const ProcessIdentity Me = ProcessInfo::Self();
    if (Me.UserSid.empty() || Me.ImagePath.empty()) {
        FailMcp("couldn't read this process's identity");
    }
    const std::wstring PipeName = ShimProtocol::PipeName(Me.UserSid, Me.SessionId, Env(L"YTM_DESKTOP_HOME"));

    // The credential belongs to the program that started us (the AI client).
    const std::optional<ProcessIdentity> Parent = ProcessInfo::Parent(Me);
    const std::wstring CredentialFile =
        CredentialDir() + L"\\pair-" + ShimProtocol::Hex64(ShimProtocol::Fnv1a64Lower(Parent ? Parent->ImagePath : std::wstring(L"unknown"))) + L".bin";

    HANDLE Pipe = INVALID_HANDLE_VALUE;
    for (int Attempt = 0; Attempt < 10; ++Attempt) {
        // SECURITY_IDENTIFICATION: the server can identify us but never act with our token.
        Pipe = CreateFileW(PipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (Pipe != INVALID_HANDLE_VALUE) {
            break;
        }
        if (GetLastError() != ERROR_PIPE_BUSY) {
            FailMcp("Unrecorded isn't running, or AI access is off (Settings > AI). Start Unrecorded, turn on AI access, then reconnect.");
        }
        WaitNamedPipeW(PipeName.c_str(), 500);
    }
    if (Pipe == INVALID_HANDLE_VALUE) {
        FailMcp("Unrecorded is busy (too many AI connections). Try again later.");
    }
    VerifyServer(Pipe, Me);

    // Hello, then wait for the reply (the user may be looking at a pairing prompt).
    std::string Hello = nlohmann::json{{"unrecorded_mcp_hello", ShimProtocol::Version}, {"credential", LoadCredential(CredentialFile)}, {"shim_version", ShimVersion}}.dump() + "\n";
    DWORD Bytes = 0;
    if (!PipeIo(Pipe, true, Hello.data(), static_cast<DWORD>(Hello.size()), Bytes, 5000)) {
        FailMcp("couldn't talk to Unrecorded");
    }
    SecureZeroMemory(Hello.data(), Hello.size());
    std::string ReplyText;
    std::string Extra;
    if (!ReadLine(Pipe, ReplyText, Extra, PairingWaitMs)) {
        FailMcp("Unrecorded didn't answer (a pairing prompt may have timed out). Reconnect to try again.");
    }
    const nlohmann::json Reply = nlohmann::json::parse(ReplyText, nullptr, false);
    const std::string Status = Reply.is_object() && Reply.contains("status") && Reply["status"].is_string() ? Reply["status"].get<std::string>() : "";
    if (Status == "paired" && Reply.contains("credential") && Reply["credential"].is_string() && ShimProtocol::IsCredential(Reply["credential"].get<std::string>())) {
        StoreCredential(CredentialFile, Reply["credential"].get<std::string>());
    } else if (Status != "ok") {
        const std::string Message = Reply.is_object() && Reply.contains("message") && Reply["message"].is_string() ? Reply["message"].get<std::string>()
                                                                                                                     : "Unrecorded refused the connection.";
        FailMcp(Message);
    }

    // Relay. Either side closing ends the process.
    HANDLE In = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE Out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!Extra.empty() && !WriteAll(Out, Extra.data(), Extra.size())) {
        ExitProcess(0);
    }
    std::thread([Pipe, In] {
        std::vector<char> Buffer(64 * 1024);
        while (true) {
            DWORD Read = 0;
            if (!ReadFile(In, Buffer.data(), static_cast<DWORD>(Buffer.size()), &Read, nullptr) || Read == 0) {
                break;
            }
            DWORD Done = 0;
            for (DWORD Offset = 0; Offset < Read; Offset += Done) {
                if (!PipeIo(Pipe, true, Buffer.data() + Offset, Read - Offset, Done, 30'000)) {
                    ExitProcess(0);
                }
            }
        }
        ExitProcess(0); // the client closed stdin
    }).detach();
    std::vector<char> Buffer(64 * 1024);
    while (true) {
        DWORD Read = 0;
        if (!PipeIo(Pipe, false, Buffer.data(), static_cast<DWORD>(Buffer.size()), Read, INFINITE)) {
            break;
        }
        if (!WriteAll(Out, Buffer.data(), Read)) {
            break;
        }
    }
    Stderr("Unrecorded closed the connection");
    ExitProcess(0);
}
