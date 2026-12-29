#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "engine/Public/Core/Result.h"
#include "engine/Public/Mcp/AiActivityLog.h"
#include "engine/Public/Mcp/ConsentGate.h"
#include "engine/Public/Mcp/McpPairingStore.h"
#include "engine/Public/Mcp/McpPipeServer.h"
#include "engine/Public/Mcp/McpServer.h"

namespace unsignedhx {
    class TaskPool;

    /** @brief "New AI client: <verified program>. Allow?" (ADR-0013). Never shows self-reported names. */
    struct McpPairingRequest {
        /** Pass back to ResolvePairing. */
        std::uint64_t RequestId = 0;
        /** "<file name> (<signer or unsigned>)". */
        std::string DisplayName;
        /** Full verified image path of the program that started the shim. */
        std::string ImagePath;
        /** Signer subject or "unsigned". */
        std::string Signer;
        /** True when the signature verified. */
        bool bSigned = false;
    };

    /** @brief The app's side of pairing and transport alerts (the Qt AiBridge). Called on worker threads. */
    class IMcpServicePresenter {
    public:
        virtual ~IMcpServicePresenter() = default;
        /** @brief Show the pairing dialog (Deny focused, the same 700 ms lock as consent). */
        virtual void ShowPairing(const McpPairingRequest& Request) = 0;
        /** @brief Close it (answered, timed out, client gone). */
        virtual void ClosePairing(std::uint64_t RequestId) = 0;
        /** @brief A security event: pipe squatting, a credential presented by the wrong program. */
        virtual void OnSecurityAlert(const std::string& Text) = 0;
        /** @brief Paired clients or live connections changed. */
        virtual void OnClientsChanged() = 0;
    };

    /** @brief Where and how the service runs. */
    struct McpServiceOptions {
        /** Pipe name, UTF-8 (ShimProtocol::PipeName, converted). */
        std::string PipeName;
        /** `<Data>/mcp/clients.json`. */
        std::filesystem::path PairingFile;
        /**
         * The shim the app shipped (`<app folder>\unrecorded-mcp.exe`): a pipe client with any other
         * image is refused before a byte is read. Empty only in tests that connect directly.
         */
        std::filesystem::path ExpectedShimPath;
        /** An unanswered pairing prompt denies after this long. */
        std::chrono::milliseconds PairingTimeout{120'000};
        /** Allow buttons are locked this long after the pairing dialog shows. */
        std::chrono::milliseconds PairingButtonLock{700};
        /** MCP identity, instructions and per-connection limits. */
        McpServerConfig Server;
    };

    /** @brief A live connection, for the activity panel. */
    struct McpLiveConnection {
        /** Connection number. */
        std::uint64_t ConnectionId = 0;
        /** Paired client id (empty while handshaking). */
        std::string ClientId;
        /** Verified display name. */
        std::string DisplayName;
        /** clientInfo.name (hint only). */
        std::string SelfReportedName;
    };

    /**
     * @brief The MCP server as the app runs it (plan 13.3): pipe, handshake and pairing, one
     *        McpSession per connection, and the "Disconnect all AI" switch (13.6).
     *
     * Per connection:
     * 1. the pipe server verified the client process: local, our session, our user;
     * 2. its image must be the shipped shim (ExpectedShimPath);
     * 3. the shim's parent process is identified (PID-reuse checked), its image and Authenticode
     *    signer verified: that is the client's identity;
     * 4. the hello's credential must match a pairing issued to that same image; otherwise the user
     *    is asked (Deny default, timeout = deny), and on approval a new credential is issued;
     * 5. then MCP flows through McpSession; writes still go through the ConsentGate.
     *
     * @note Thread-safe. Calls from the GUI thread never block on the pipe.
     */
    class McpService {
    public:
        /**
         * @brief Builds a stopped service. Every reference outlives it.
         */
        McpService(McpServiceOptions InOptions, const ToolRegistry& InRegistry, std::vector<McpPrompt> InPrompts, McpResourceProvider InResources,
                   ConsentGate& InGate, AiActivityLog& InLog, TaskPool& InPool);
        ~McpService();
        McpService(const McpService&) = delete;
        McpService& operator=(const McpService&) = delete;

        /** @brief Sets the presenter (null: pairing is always denied). */
        void SetPresenter(IMcpServicePresenter* InPresenter);

        /** @brief Loads pairings and starts the pipe (InvalidState when squatted). */
        Result<void> Start();
        /** @brief Closes the listener and every connection (pairings kept). */
        void Stop();
        /** @brief Listening? */
        bool IsRunning() const;
        /** @brief True if the last Start() found the pipe name squatted. */
        bool WasSquatted() const { return bSquatted.load(); }

        /**
         * @brief "Disconnect all AI" (m3): closes the listener, revokes every pairing, cancels every
         *        in-flight call and pending prompt. MCP stays off until Start() again.
         */
        void DisconnectAll();

        /** @brief The user's answer to a pairing prompt (InvalidState: Allow inside the 700 ms lock). */
        Result<void> ResolvePairing(std::uint64_t RequestId, bool bAllow);
        /** @brief Paired clients. */
        std::vector<McpClientRecord> ListClients() const;
        /** @brief Live connections. */
        std::vector<McpLiveConnection> ListConnections() const;
        /** @brief Per-client switch: off also closes its connections and cancels its calls. */
        Result<void> SetClientEnabled(const std::string& ClientId, bool bEnabled);
        /** @brief Forgets a client and closes its connections. */
        Result<void> RevokeClient(const std::string& ClientId);

    private:
        /** Per-connection state. */
        struct Live {
            std::shared_ptr<McpPipeConnection> Connection;
            std::shared_ptr<McpSession> Session;
            AiCaller Caller;
            bool bHandshakeDone = false;
        };
        /** A pairing prompt waiting for an answer. */
        struct PendingPairing {
            McpPairingRequest Request;
            std::chrono::steady_clock::time_point ShownAt;
            std::optional<bool> bAnswer;
            bool bCancelled = false;
        };

        /** The hello: identity, pairing, reply. Runs on the connection's reader thread. */
        void Handshake(const std::shared_ptr<McpPipeConnection>& Connection, const std::string& Line);
        /** Closes every connection of a client. */
        void CloseClientConnections(const std::string& ClientId);
        /** Tells the presenter something changed. */
        void NotifyChanged();

        /** Options. */
        McpServiceOptions Options;
        /** Tools. */
        const ToolRegistry& Registry;
        /** Prompts. */
        std::vector<McpPrompt> Prompts;
        /** Resources. */
        McpResourceProvider Resources;
        /** Consent. */
        ConsentGate& Gate;
        /** Activity. */
        AiActivityLog& Activity;
        /** Tool pool. */
        TaskPool& Pool;
        /** Pairings. */
        McpPairingStore Store;
        /** Set when the pipe name was squatted. */
        std::atomic<bool> bSquatted{false};

        /** Guards the members below. */
        mutable std::mutex Mutex;
        /** Wakes pairing waiters. */
        std::condition_variable PairingCv;
        /** Presenter (not owned). */
        IMcpServicePresenter* Presenter = nullptr;
        /** Connections by id. */
        std::map<std::uint64_t, Live> Connections;
        /** Pairing prompts by id. */
        std::map<std::uint64_t, PendingPairing> Pairings;
        /** Next pairing id. */
        std::uint64_t NextPairingId = 1;
        /** The pipe (null when stopped). */
        std::unique_ptr<McpPipeServer> Pipe;
    };
} // namespace unsignedhx
