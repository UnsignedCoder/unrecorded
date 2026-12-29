#include <gtest/gtest.h>

#include <windows.h>

#include <condition_variable>
#include <deque>
#include <format>
#include <thread>

#include "engine/Public/Core/TaskPool.h"
#include "engine/Public/Mcp/McpPairingStore.h"
#include "engine/Public/Mcp/McpPipeServer.h"
#include "engine/Public/Mcp/McpService.h"
#include "engine/Public/Platform/Win/ProcessIdentity.h"
#include "engine/Public/Platform/Win/ShimPipe.h"
#include "tests/common/TestTempDir.h"

using namespace unsignedhx;
using Json = nlohmann::json;

namespace {
    /** The built shim (CMake passes it with forward slashes). */
    std::wstring ShimPath() {
        std::wstring Path = YTM_SHIM_PATH_W;
        std::ranges::replace(Path, L'/', L'\\');
        return Path;
    }

    std::wstring UniquePipe(const wchar_t* Tag) {
        return std::format(L"\\\\.\\pipe\\unrecorded-mcp-test-{}-{}-{}", Tag, GetCurrentProcessId(), GetTickCount64());
    }

    std::filesystem::path FreshDir(const char* Name) {
        const auto Dir = Testing::TestTempDir("ytm-mcp-transport") / Name;
        std::error_code Ec;
        std::filesystem::remove_all(Dir, Ec); // plain files only: never a build folder or junction
        std::filesystem::create_directories(Dir);
        return Dir;
    }

    /** A raw client: connects with SECURITY_IDENTIFICATION like the shim does. */
    HANDLE Connect(const std::wstring& Name) {
        for (int I = 0; I < 50; ++I) {
            HANDLE H = CreateFileW(Name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
            if (H != INVALID_HANDLE_VALUE || GetLastError() != ERROR_PIPE_BUSY) {
                return H;
            }
            WaitNamedPipeW(Name.c_str(), 100);
        }
        return INVALID_HANDLE_VALUE;
    }

    std::string ReadLineFrom(HANDLE H) {
        std::string Line;
        char C = 0;
        DWORD Read = 0;
        while (ReadFile(H, &C, 1, &Read, nullptr) && Read == 1) {
            if (C == '\n') {
                return Line;
            }
            Line += C;
        }
        return Line;
    }

    void WriteLine(HANDLE H, const std::string& Line) {
        const std::string Framed = Line + "\n";
        DWORD Written = 0;
        WriteFile(H, Framed.data(), static_cast<DWORD>(Framed.size()), &Written, nullptr);
    }

    /** Auto-approving presenters, answering after the 700 ms locks like a person would. */
    class AutoUi : public IMcpServicePresenter, public IConsentPresenter {
    public:
        McpService* Service = nullptr;
        ConsentGate* Gate = nullptr;
        bool bAllowPairing = true;
        ConsentChoice Consent = ConsentChoice::AllowOnce;
        std::atomic<int> PairingPrompts{0};
        std::atomic<int> ConsentPrompts{0};
        std::vector<std::string> Alerts;
        std::mutex Mutex;
        std::vector<std::jthread> Answerers;
        void ShowPairing(const McpPairingRequest& R) override {
            ++PairingPrompts;
            std::scoped_lock Lock(Mutex);
            Answerers.emplace_back([this, Id = R.RequestId] {
                std::this_thread::sleep_for(std::chrono::milliseconds(750));
                (void)Service->ResolvePairing(Id, bAllowPairing);
            });
        }
        void ClosePairing(std::uint64_t) override {}
        void OnSecurityAlert(const std::string& Text) override {
            std::scoped_lock Lock(Mutex);
            Alerts.push_back(Text);
        }
        void OnClientsChanged() override {}
        void ShowPrompt(const ConsentPrompt& P) override {
            ++ConsentPrompts;
            std::scoped_lock Lock(Mutex);
            Answerers.emplace_back([this, Id = P.PromptId] {
                std::this_thread::sleep_for(std::chrono::milliseconds(750));
                (void)Gate->Resolve(Id, Consent);
            });
        }
        void ClosePrompt(std::uint64_t) override {}
        void OnClientSuspended(const AiCaller&) override {}
    };

    /** A child process with piped stdio. */
    struct Child {
        HANDLE Process = nullptr;
        HANDLE StdinWrite = nullptr;
        HANDLE StdoutRead = nullptr;
        std::string Stderr;
        HANDLE StderrRead = nullptr;
        ~Child() {
            if (StdinWrite) { CloseHandle(StdinWrite); }
            if (Process) {
                if (WaitForSingleObject(Process, 5000) != WAIT_OBJECT_0) {
                    TerminateProcess(Process, 9);
                }
                CloseHandle(Process);
            }
            if (StdoutRead) { CloseHandle(StdoutRead); }
            if (StderrRead) { CloseHandle(StderrRead); }
        }
        DWORD ExitCode() {
            WaitForSingleObject(Process, 20'000);
            DWORD Code = 0;
            GetExitCodeProcess(Process, &Code);
            return Code;
        }
        std::string ReadStderr() {
            std::string Out;
            char Buf[4096];
            DWORD Avail = 0;
            while (PeekNamedPipe(StderrRead, nullptr, 0, nullptr, &Avail, nullptr) && Avail > 0) {
                DWORD Read = 0;
                ReadFile(StderrRead, Buf, sizeof(Buf), &Read, nullptr);
                Out.append(Buf, Read);
            }
            return Out;
        }
    };

    /** Starts the shim with extra environment variables (the rest is inherited). */
    std::unique_ptr<Child> StartShim(const std::vector<std::pair<std::wstring, std::wstring>>& Env) {
        SECURITY_ATTRIBUTES Inherit{sizeof(Inherit), nullptr, TRUE};
        auto C = std::make_unique<Child>();
        HANDLE StdinRead = nullptr;
        HANDLE StdoutWrite = nullptr;
        HANDLE StderrWrite = nullptr;
        CreatePipe(&StdinRead, &C->StdinWrite, &Inherit, 0);
        CreatePipe(&C->StdoutRead, &StdoutWrite, &Inherit, 0);
        CreatePipe(&C->StderrRead, &StderrWrite, &Inherit, 0);
        SetHandleInformation(C->StdinWrite, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(C->StdoutRead, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(C->StderrRead, HANDLE_FLAG_INHERIT, 0);
        for (const auto& [Name, Value] : Env) {
            SetEnvironmentVariableW(Name.c_str(), Value.c_str());
        }
        STARTUPINFOW Si{};
        Si.cb = sizeof(Si);
        Si.dwFlags = STARTF_USESTDHANDLES;
        Si.hStdInput = StdinRead;
        Si.hStdOutput = StdoutWrite;
        Si.hStdError = StderrWrite;
        PROCESS_INFORMATION Pi{};
        std::wstring Cmd = L"\"" + ShimPath() + L"\"";
        const BOOL bOk = CreateProcessW(nullptr, Cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &Si, &Pi);
        for (const auto& [Name, Value] : Env) {
            SetEnvironmentVariableW(Name.c_str(), nullptr);
        }
        CloseHandle(StdinRead);
        CloseHandle(StdoutWrite);
        CloseHandle(StderrWrite);
        EXPECT_TRUE(bOk) << "couldn't start the shim";
        if (bOk) {
            CloseHandle(Pi.hThread);
            C->Process = Pi.hProcess;
        }
        return C;
    }

    std::wstring SelfImage() {
        wchar_t Path[MAX_PATH * 4];
        GetModuleFileNameW(nullptr, Path, MAX_PATH * 4);
        return Path;
    }

    /** The service wiring a real app uses, with a tiny tool set. */
    struct ServiceRig {
        ToolRegistry Registry;
        ConsentGate Gate;
        AiActivityLog Log;
        TaskPool Pool{2};
        AutoUi Ui;
        std::wstring Home;
        std::unique_ptr<McpService> Service;
        int Writes = 0;
        explicit ServiceRig(const char* Name, std::wstring ExpectedShim = ShimPath()) {
            const auto Dir = FreshDir(Name);
            Home = Dir.wstring();
            (void)Registry.Register({"get_queue", "Queue", "Reads.", Json::parse(R"({"type":"object","additionalProperties":false})"),
                                     Json::parse(R"({"type":"object","properties":{"revision":{"type":"integer"}},"required":["revision"]})"), {}, ToolKind::Read,
                                     [](const Json&, const ToolCallContext&) -> Result<ToolResult> {
                                         ToolResult R;
                                         R.Structured = {{"revision", 7}};
                                         return R;
                                     }});
            (void)Registry.Register({"queue_add", "Add", "Writes.", Json::parse(R"({"type":"object","additionalProperties":false})"),
                                     Json::parse(R"({"type":"object","properties":{"applied":{"type":"boolean"}},"required":["applied"]})"),
                                     {false, false, false, true}, ToolKind::Write, [this](const Json&, const ToolCallContext& Context) -> Result<ToolResult> {
                                         WriteProposal P;
                                         P.ToolName = "queue_add";
                                         P.Summary = "Add 1 song";
                                         const ConsentOutcome O = Gate.RequestWrite(Context.Caller, P, Context.Cancel);
                                         ToolResult R;
                                         R.Structured = {{"applied", O.bAllowed}};
                                         Writes += O.bAllowed ? 1 : 0;
                                         return R;
                                     }});
            const ProcessIdentity Me = ProcessInfo::Self();
            McpServiceOptions Options;
            Options.PipeName = ProcessInfo::ToUtf8(ShimProtocol::PipeName(Me.UserSid, Me.SessionId, Home));
            Options.PairingFile = Dir / "clients.json";
            Options.ExpectedShimPath = std::filesystem::path(ExpectedShim);
            Options.PairingTimeout = std::chrono::milliseconds(10'000);
            Options.Server.Version = "test";
            Service = std::make_unique<McpService>(Options, Registry, std::vector<McpPrompt>{}, McpResourceProvider{}, Gate, Log, Pool);
            Ui.Service = Service.get();
            Ui.Gate = &Gate;
            Service->SetPresenter(&Ui);
            Gate.SetPresenter(&Ui);
        }
        ~ServiceRig() {
            Gate.SetPresenter(nullptr);
            Service.reset();
        }
        std::vector<std::pair<std::wstring, std::wstring>> ShimEnv() const {
            return {{L"YTM_DESKTOP_HOME", Home}, {L"UNRECORDED_MCP_DEV_SERVER_IMAGE", SelfImage()}};
        }
    };

    void Send(Child& C, const std::string& Line) {
        const std::string Framed = Line + "\n";
        DWORD Written = 0;
        WriteFile(C.StdinWrite, Framed.data(), static_cast<DWORD>(Framed.size()), &Written, nullptr);
    }

    Json Receive(Child& C) {
        const std::string Line = ReadLineFrom(C.StdoutRead);
        return Json::parse(Line, nullptr, false);
    }
} // namespace

TEST(McpPipe, SecurityDescriptorIsOwnerOnlyWithNoEveryoneAce) {
    const std::string Sddl = McpPipeServer::SecurityDescriptorFor("S-1-5-21-1-2-3-1001");
    EXPECT_TRUE(Sddl.starts_with("D:P(A;;GA;;;S-1-5-21-1-2-3-1001)")) << "protected DACL, owner allowed";
    EXPECT_NE(Sddl.find("(D;;GA;;;NU)"), std::string::npos) << "network logons denied";
    EXPECT_NE(Sddl.find("(D;;GA;;;AN)"), std::string::npos) << "anonymous denied";
    EXPECT_EQ(Sddl.find(";;;WD)"), std::string::npos) << "no Everyone ACE: an Everyone deny would lock out the owner";
    EXPECT_NE(Sddl.find("S:(ML;;NW;;;ME)"), std::string::npos) << "medium label, no write up";
}

TEST(McpPipe, SquattedNameIsASecurityEventWithNoFallback) {
    const std::wstring Name = UniquePipe(L"squat");
    // The squatter: any process that creates the name first.
    HANDLE Squatter = CreateNamedPipeW(Name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE, PIPE_UNLIMITED_INSTANCES, 4096, 4096, 0, nullptr);
    ASSERT_NE(Squatter, INVALID_HANDLE_VALUE);
    std::string Alert;
    McpPipeCallbacks Callbacks;
    Callbacks.OnSquatDetected = [&](const std::string& Text) { Alert = Text; };
    McpPipeServer Server({ProcessInfo::ToUtf8(Name)}, Callbacks);
    auto Started = Server.Start();
    ASSERT_FALSE(Started);
    EXPECT_EQ(Started.error().Code, ErrorCode::InvalidState);
    EXPECT_FALSE(Alert.empty());
    EXPECT_FALSE(Server.IsRunning());
    CloseHandle(Squatter);
}

TEST(McpPipe, RemotePathClientsAreRejected) {
    const std::wstring Name = UniquePipe(L"remote");
    McpPipeServer Server({ProcessInfo::ToUtf8(Name)}, {});
    ASSERT_TRUE(Server.Start());
    // The same pipe through the SMB redirector looks remote: PIPE_REJECT_REMOTE_CLIENTS refuses it
    // (or the redirector isn't running at all); either way no connection is made.
    const std::wstring Remote = L"\\\\localhost\\pipe\\" + Name.substr(9);
    HANDLE H = CreateFileW(Remote.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    const DWORD Error = GetLastError();
    if (H != INVALID_HANDLE_VALUE) {
        // Some systems open the handle and fail the first I/O instead.
        char Byte = 'x';
        DWORD Written = 0;
        const BOOL bWrote = WriteFile(H, &Byte, 1, &Written, nullptr);
        CloseHandle(H);
        EXPECT_FALSE(bWrote) << "a remote-path client could talk to the pipe";
    } else {
        SUCCEED() << "refused with error " << Error;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(Server.GetConnectionCount(), 0);
}

TEST(McpPipe, LinesAreFramedAndOversizeLinesDisconnect) {
    const std::wstring Name = UniquePipe(L"lines");
    std::mutex Mutex;
    std::condition_variable Cv;
    std::vector<std::string> Lines;
    bool bClosed = false;
    McpPipeCallbacks Callbacks;
    Callbacks.OnLine = [&](const std::shared_ptr<McpPipeConnection>& C, std::string Line) {
        C->Write("echo:" + Line);
        std::scoped_lock Lock(Mutex);
        Lines.push_back(std::move(Line));
        Cv.notify_all();
    };
    Callbacks.OnClosed = [&](const std::shared_ptr<McpPipeConnection>&) {
        std::scoped_lock Lock(Mutex);
        bClosed = true;
        Cv.notify_all();
    };
    McpPipeServer Server({ProcessInfo::ToUtf8(Name), 4, 1024}, Callbacks);
    ASSERT_TRUE(Server.Start());
    HANDLE H = Connect(Name);
    ASSERT_NE(H, INVALID_HANDLE_VALUE);
    WriteLine(H, "one\r");
    WriteLine(H, "two");
    EXPECT_EQ(ReadLineFrom(H), "echo:one");
    EXPECT_EQ(ReadLineFrom(H), "echo:two");
    const std::string Huge(4096, 'x');
    DWORD Written = 0;
    WriteFile(H, Huge.data(), static_cast<DWORD>(Huge.size()), &Written, nullptr);
    std::unique_lock Lock(Mutex);
    EXPECT_TRUE(Cv.wait_for(Lock, std::chrono::seconds(5), [&] { return bClosed; })) << "an oversize line closes the connection";
    Lock.unlock();
    CloseHandle(H);
}

TEST(McpService, ClientsThatAreNotTheShippedShimAreRefused) {
    ServiceRig Rig("notshim"); // expects the real shim image
    ASSERT_TRUE(Rig.Service->Start());
    const ProcessIdentity Me = ProcessInfo::Self();
    HANDLE H = Connect(ShimProtocol::PipeName(Me.UserSid, Me.SessionId, Rig.Home));
    ASSERT_NE(H, INVALID_HANDLE_VALUE);
    WriteLine(H, R"({"unrecorded_mcp_hello":1,"credential":""})");
    char Byte = 0;
    DWORD Read = 0;
    EXPECT_FALSE(ReadFile(H, &Byte, 1, &Read, nullptr) && Read > 0) << "the test process isn't the shim: closed without a reply";
    CloseHandle(H);
    EXPECT_EQ(Rig.Ui.PairingPrompts.load(), 0);
}

TEST(McpService, PairingBindsTheCredentialToTheVerifiedProgram) {
    ServiceRig Rig("pairing", L""); // direct connections allowed: the test process is the "shim"
    ASSERT_TRUE(Rig.Service->Start());
    const ProcessIdentity Me = ProcessInfo::Self();
    const std::wstring Pipe = ShimProtocol::PipeName(Me.UserSid, Me.SessionId, Rig.Home);
    HANDLE H = Connect(Pipe);
    ASSERT_NE(H, INVALID_HANDLE_VALUE);
    WriteLine(H, R"({"unrecorded_mcp_hello":1,"credential":""})");
    const Json Reply = Json::parse(ReadLineFrom(H));
    ASSERT_EQ(Reply["status"], "paired") << Reply.dump();
    const std::string Credential = Reply["credential"];
    EXPECT_TRUE(ShimProtocol::IsCredential(Credential));
    EXPECT_EQ(Rig.Ui.PairingPrompts.load(), 1);
    ASSERT_EQ(Rig.Service->ListClients().size(), 1u);
    const McpClientRecord Record = Rig.Service->ListClients()[0];
    EXPECT_NE(Record.CredentialHash, Credential) << "only the hash is stored";
    EXPECT_EQ(std::filesystem::path(Record.ImagePath).filename(), std::filesystem::path(ProcessInfo::Parent(Me)->ImagePath).filename())
        << "identity = the verified parent of the connecting process";
    CloseHandle(H);

    // Same credential, same program: no prompt.
    H = Connect(Pipe);
    WriteLine(H, std::format(R"({{"unrecorded_mcp_hello":1,"credential":"{}"}})", Credential));
    EXPECT_EQ(Json::parse(ReadLineFrom(H))["status"], "ok");
    EXPECT_EQ(Rig.Ui.PairingPrompts.load(), 1);
    CloseHandle(H);

    // The store refuses the credential for any other program image.
    McpPairingStore Store(std::filesystem::path(Rig.Home) / "clients.json");
    ASSERT_TRUE(Store.Load());
    McpClientRecord Found;
    EXPECT_EQ(Store.Find(Credential, "C:\\Evil\\other.exe", Found), McpPairingStore::MatchKind::WrongImage);
    EXPECT_EQ(Store.Find(std::string(64, 'a'), Record.ImagePath, Found), McpPairingStore::MatchKind::Unknown);

    // Denied pairing: no record, connection closed with a reason.
    Rig.Ui.bAllowPairing = false;
    (void)Rig.Service->RevokeClient(Record.ClientId);
    H = Connect(Pipe);
    WriteLine(H, R"({"unrecorded_mcp_hello":1,"credential":""})");
    EXPECT_EQ(Json::parse(ReadLineFrom(H))["status"], "denied");
    EXPECT_TRUE(Rig.Service->ListClients().empty());
    CloseHandle(H);
}

TEST(McpService, AHelloWithTheWrongTypesIsDeniedNotACrash) {
    // value("unrecorded_mcp_hello", 0) threw type_error on a string, on a pipe thread with
    // nothing to catch it: one bad line from any local process ended the app.
    ServiceRig Rig("badhello", L"");
    ASSERT_TRUE(Rig.Service->Start());
    const ProcessIdentity Me = ProcessInfo::Self();
    const std::wstring Pipe = ShimProtocol::PipeName(Me.UserSid, Me.SessionId, Rig.Home);
    for (const char* Hello : {R"({"unrecorded_mcp_hello":"1","credential":""})", R"({"unrecorded_mcp_hello":null})",
                              R"({"unrecorded_mcp_hello":1.5})", R"({"unrecorded_mcp_hello":[1]})", R"({"credential":""})"}) {
        HANDLE H = Connect(Pipe);
        ASSERT_NE(H, INVALID_HANDLE_VALUE) << Hello;
        WriteLine(H, Hello);
        EXPECT_EQ(Json::parse(ReadLineFrom(H))["status"], "denied") << Hello;
        CloseHandle(H);
    }
    EXPECT_EQ(Rig.Ui.PairingPrompts.load(), 0);
    // Still serving: a correct hello pairs.
    HANDLE H = Connect(Pipe);
    ASSERT_NE(H, INVALID_HANDLE_VALUE);
    WriteLine(H, R"({"unrecorded_mcp_hello":1,"credential":""})");
    EXPECT_EQ(Json::parse(ReadLineFrom(H))["status"], "paired");
    CloseHandle(H);
}

TEST(McpShim, SignerRuleNeverAcceptsAWrongOrMissingSigner) {
    using ShimProtocol::CheckSigners;
    using ShimProtocol::SignerVerdict;
    EXPECT_EQ(CheckSigners(true, "aa", true, "aa", false), SignerVerdict::Accept);
    EXPECT_EQ(CheckSigners(true, "aa", true, "bb", false), SignerVerdict::Reject) << "wrong signer";
    EXPECT_EQ(CheckSigners(true, "aa", true, "bb", true), SignerVerdict::Reject) << "wrong signer, even in dev";
    EXPECT_EQ(CheckSigners(true, "aa", false, "", true), SignerVerdict::Reject) << "a signed shim never accepts an unsigned server";
    EXPECT_EQ(CheckSigners(false, "", true, "aa", true), SignerVerdict::Reject);
    EXPECT_EQ(CheckSigners(false, "", false, "", false), SignerVerdict::Reject) << "release: unsigned is refused";
    EXPECT_EQ(CheckSigners(false, "", false, "", true), SignerVerdict::AcceptUnsignedDev);
    EXPECT_EQ(CheckSigners(true, "", true, "", false), SignerVerdict::Reject) << "an empty thumbprint never matches";
}

TEST(McpShim, VerifySignerTellsSignedFromUnsigned) {
    EXPECT_FALSE(ProcessInfo::VerifySigner(SelfImage()).bVerified) << "dev test binaries are unsigned";
    EXPECT_FALSE(ProcessInfo::VerifySigner(L"C:\\definitely\\not\\here.exe").bVerified);
    wchar_t ProgramFiles[MAX_PATH] = {};
    GetEnvironmentVariableW(L"ProgramFiles(x86)", ProgramFiles, MAX_PATH);
    wchar_t VcpkgRoot[MAX_PATH] = {};
    GetEnvironmentVariableW(L"VCPKG_ROOT", VcpkgRoot, MAX_PATH);
    const std::wstring Candidates[] = {std::wstring(ProgramFiles) + L"\\Microsoft Visual Studio\\Installer\\vswhere.exe",
                                       VcpkgRoot[0] != L'\0' ? std::wstring(VcpkgRoot) + L"\\vcpkg.exe" : std::wstring()};
    for (const std::wstring& Path : Candidates) {
        if (GetFileAttributesW(Path.c_str()) == INVALID_FILE_ATTRIBUTES) {
            continue;
        }
        const SignerInfo S = ProcessInfo::VerifySigner(Path);
        EXPECT_TRUE(S.bVerified) << ProcessInfo::ToUtf8(Path);
        EXPECT_NE(S.Subject.find("Microsoft"), std::string::npos) << S.Subject;
        EXPECT_EQ(S.Thumbprint.size(), 40u);
        return;
    }
    GTEST_SKIP() << "no Microsoft-signed binary with an embedded signature found";
}

TEST(McpShim, AnswersWithAClearErrorWhenTheAppIsNotRunning) {
    const auto Dir = FreshDir("noapp");
    auto Shim = StartShim({{L"YTM_DESKTOP_HOME", Dir.wstring()}});
    ASSERT_TRUE(Shim->Process);
    Send(*Shim, R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25"}})");
    const Json Reply = Receive(*Shim);
    ASSERT_TRUE(Reply.is_object());
    EXPECT_EQ(Reply["id"], 1);
    EXPECT_EQ(Reply["error"]["code"], -32000);
    EXPECT_NE(Reply["error"]["message"].get<std::string>().find("isn't running"), std::string::npos);
    EXPECT_EQ(Shim->ExitCode(), 2u);
}

TEST(McpShim, RefusesASquatterServingThePipe) {
    // A different program owns the pipe name. Without the dev override the shim expects
    // ytm-desktop.exe next to itself, so it must refuse the test process before sending anything.
    const auto Dir = FreshDir("squatter");
    const ProcessIdentity Me = ProcessInfo::Self();
    const std::wstring Name = ShimProtocol::PipeName(Me.UserSid, Me.SessionId, Dir.wstring());
    std::atomic<bool> bGotBytes{false};
    McpPipeCallbacks Callbacks;
    Callbacks.OnLine = [&](const std::shared_ptr<McpPipeConnection>&, std::string) { bGotBytes = true; };
    McpPipeServer Squatter({ProcessInfo::ToUtf8(Name)}, Callbacks);
    ASSERT_TRUE(Squatter.Start());
    auto Shim = StartShim({{L"YTM_DESKTOP_HOME", Dir.wstring()}});
    Send(*Shim, R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25"}})");
    const Json Reply = Receive(*Shim);
    EXPECT_EQ(Reply["error"]["code"], -32000);
    EXPECT_NE(Reply["error"]["message"].get<std::string>().find("unexpected program"), std::string::npos) << Reply.dump();
    EXPECT_FALSE(bGotBytes.load()) << "no byte (no credential) was sent to the squatter";
}

TEST(McpShim, EndToEndPairsListsReadsAndWritesThroughConsent) {
    ServiceRig Rig("e2e");
    ASSERT_TRUE(Rig.Service->Start());
    for (int Run = 0; Run < 2; ++Run) {
        auto Shim = StartShim(Rig.ShimEnv());
        ASSERT_TRUE(Shim->Process);
        Send(*Shim, R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25","capabilities":{},"clientInfo":{"name":"e2e","version":"1"}}})");
        const Json Init = Receive(*Shim);
        ASSERT_EQ(Init["result"]["protocolVersion"], "2025-11-25") << Init.dump() << Shim->ReadStderr();
        Send(*Shim, R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
        Send(*Shim, R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})");
        const Json List = Receive(*Shim);
        ASSERT_EQ(List["result"]["tools"].size(), 2u);
        Send(*Shim, R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"get_queue","arguments":{}}})");
        EXPECT_EQ(Receive(*Shim)["result"]["structuredContent"]["revision"], 7);
        Send(*Shim, R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"queue_add","arguments":{}}})");
        EXPECT_EQ(Receive(*Shim)["result"]["structuredContent"]["applied"], true);
        EXPECT_EQ(Rig.Ui.ConsentPrompts.load(), Run + 1) << "every write went through the ConsentGate";
        CloseHandle(Shim->StdinWrite);
        Shim->StdinWrite = nullptr;
        EXPECT_EQ(Shim->ExitCode(), 0u);
    }
    EXPECT_EQ(Rig.Ui.PairingPrompts.load(), 1) << "the second run reused the DPAPI-stored credential";
    EXPECT_EQ(Rig.Writes, 2);
    ASSERT_EQ(Rig.Service->ListClients().size(), 1u);
    EXPECT_NE(Rig.Service->ListClients()[0].DisplayName.find("ytm_engine_tests.exe"), std::string::npos)
        << "the client identity is the shim's verified parent, not clientInfo.name";

    // Disconnect all AI: listener closed, pairings revoked.
    Rig.Service->DisconnectAll();
    EXPECT_FALSE(Rig.Service->IsRunning());
    EXPECT_TRUE(Rig.Service->ListClients().empty());
    auto After = StartShim(Rig.ShimEnv());
    Send(*After, R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-11-25"}})");
    EXPECT_EQ(Receive(*After)["error"]["code"], -32000);
}
