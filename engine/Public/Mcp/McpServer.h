#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/RateLimiter.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Mcp/ToolRegistry.h"

namespace unsignedhx {
    class TaskPool;

    /**
     * @brief The one MCP revision we speak (ADR-0110). Version negotiation: whatever the client asks
     *        for, `initialize` answers with this; a client that can't speak it disconnects.
     *
     * 2025-11-25 is the last handshake-based ("legacy") revision. The current revision on
     * modelcontextprotocol.io (2026-07-28) is stateless; dual-era clients probe with
     * `server/discover`, get −32601 from us and fall back to `initialize`, as that revision's stdio
     * binding specifies.
     */
    inline constexpr const char* McpProtocolVersion = "2025-11-25";

    /** @brief JSON-RPC 2.0 / MCP error codes we send (the −326xx range and MCP's −32002). */
    namespace McpErrors {
        inline constexpr int ParseError = -32700;
        inline constexpr int InvalidRequest = -32600;
        inline constexpr int MethodNotFound = -32601;
        inline constexpr int InvalidParams = -32602;
        inline constexpr int InternalError = -32603;
        /** MCP: resource not found. */
        inline constexpr int ResourceNotFound = -32002;
        /** Implementation-defined server error: per-connection rate or concurrency limit. */
        inline constexpr int LimitExceeded = -32000;
        /** Implementation-defined server error: a request before `initialize`. */
        inline constexpr int NotInitialized = -32001;
    } // namespace McpErrors

    /** @brief Limits for one connection (AI_AND_MCP §2 "Limits"). */
    struct McpLimits {
        /** Largest message, bytes (ParseJson's cap, also enforced by the transport). */
        std::size_t MaxMessageBytes = 1024 * 1024;
        /** Deepest JSON nesting. */
        std::size_t MaxDepth = 64;
        /** Requests per connection: burst. */
        double RequestBurst = 30;
        /** Requests per connection: sustained per second. */
        double RequestsPerSecond = 2;
        /** Tool calls and resource reads running at once per connection. */
        int MaxInFlight = 4;
        /** Items per page in the list methods. */
        std::size_t PageSize = 50;
    };

    /** @brief A prompt argument as published by `prompts/list`. */
    struct McpPromptArgument {
        /** Argument name. */
        std::string Name;
        /** Description. */
        std::string Description;
        /** Required? */
        bool bRequired = false;
    };

    /** @brief A prompt template (`liner_notes`, `discover_artists`, ...). The text is ours; arguments are sanitised. */
    struct McpPrompt {
        /** Name. */
        std::string Name;
        /** Title. */
        std::string Title;
        /** Description. */
        std::string Description;
        /** Arguments. */
        std::vector<McpPromptArgument> Arguments;
        /** Renders the user message from the (string) arguments; InvalidArgument for a bad value. */
        std::function<Result<std::string>(const std::map<std::string, std::string>& Arguments)> Render;
    };

    /** @brief A concrete resource for `resources/list`. */
    struct McpResource {
        /** URI (`unrecorded://stats/last_7_days`). */
        std::string Uri;
        /** Name. */
        std::string Name;
        /** Title. */
        std::string Title;
        /** Description. */
        std::string Description;
        /** MIME type. */
        std::string MimeType = "application/json";
    };

    /** @brief A resource template for `resources/templates/list`. */
    struct McpResourceTemplate {
        /** RFC 6570 template (`unrecorded://stats/{period}`). */
        std::string UriTemplate;
        /** Name. */
        std::string Name;
        /** Title. */
        std::string Title;
        /** Description. */
        std::string Description;
        /** MIME type. */
        std::string MimeType = "application/json";
    };

    /** @brief Resources: what to list and how to read. Read runs on the TaskPool. */
    struct McpResourceProvider {
        /** Concrete resources. */
        std::vector<McpResource> Resources;
        /** Templates. */
        std::vector<McpResourceTemplate> Templates;
        /** Reads a URI: the JSON text, NotFound for an unknown URI. */
        std::function<Result<std::string>(const std::string& Uri, const AiCaller& Caller, std::stop_token Cancel)> Read;
    };

    /** @brief Shared server state: the registry, prompts, resources, identity, limits. Sessions borrow it. */
    struct McpServerConfig {
        /** serverInfo.name. */
        std::string Name = "unrecorded";
        /** serverInfo.title. */
        std::string Title = "Unrecorded";
        /** serverInfo.version. */
        std::string Version = "0.0.0";
        /** `instructions` returned by initialize (app-written). */
        std::string Instructions;
        /** Limits per connection. */
        McpLimits Limits;
    };

    /**
     * @brief One MCP connection: our own JSON-RPC 2.0 + MCP 2025-11-25 server side (ADR-0012, ADR-0110).
     *
     * Supported: `initialize` (+ `notifications/initialized`), `ping`, `tools/list`, `tools/call`,
     * `resources/list`, `resources/templates/list`, `resources/read`, `prompts/list`, `prompts/get`,
     * `notifications/cancelled` (stops the call's stop_token, which aborts InnerTube waits; no
     * response is sent for a cancelled request), progress tokens (`notifications/progress`), opaque
     * cursors on the list methods, `structuredContent` + `outputSchema`, `isError` for tool failures.
     *
     * Not supported, and not declared: JSON-RPC batches (an array is −32600), sampling, elicitation,
     * roots, logging, completions, subscriptions, tasks and experimental capabilities. We never send
     * requests to the client.
     *
     * Every message goes through ParseJson (1 MB, depth 64). Unknown fields are ignored; wrong types
     * are −32602. Logs carry the method and tool name only (m1), never arguments or results.
     *
     * @note HandleMessage is called by one reader thread per connection. Tool calls and resource
     *       reads run on the TaskPool; responses go to the Sink from any thread (the Sink must be
     *       thread-safe and must not block for long).
     */
    class McpSession {
    public:
        /** @brief Receives each outgoing JSON-RPC message (one line, no trailing newline). */
        using Sink = std::function<void(std::string Message)>;

        /**
         * @brief Builds a session.
         * @param InConfig Server identity and limits (copied).
         * @param InRegistry Tools (outlives the session).
         * @param InPrompts Prompts (copied).
         * @param InResources Resources (copied).
         * @param InPool Where tool calls run (outlives the session).
         * @param InCaller The verified caller.
         * @param InSink Output.
         */
        McpSession(McpServerConfig InConfig, const ToolRegistry& InRegistry, std::vector<McpPrompt> InPrompts, McpResourceProvider InResources,
                   TaskPool& InPool, AiCaller InCaller, Sink InSink);
        /** @brief Cancels in-flight calls and waits for them to finish. */
        ~McpSession();
        McpSession(const McpSession&) = delete;
        McpSession& operator=(const McpSession&) = delete;

        /**
         * @brief Handles one incoming message (one line of the stdio framing).
         * @param Message Raw JSON text.
         */
        void HandleMessage(std::string_view Message);

        /** @brief Cancels every in-flight request (disconnect, "Disconnect all AI"). Their responses are dropped. */
        void CancelAll();

        /** @brief Blocks until no request is in flight (tests, teardown). */
        void WaitIdle();

        /** @brief The verified caller, with `SelfReportedName` filled from `initialize`. */
        AiCaller GetCaller() const;

        /** @brief True once `initialize` was answered. */
        bool IsInitialized() const { return bInitialized.load(); }

    private:
        /** Routes a parsed request or notification. */
        void Dispatch(const nlohmann::json& Message);
        /** Sends a result for Id. */
        void Reply(const nlohmann::json& Id, nlohmann::json Result);
        /** Sends an error for Id. */
        void ReplyError(const nlohmann::json& Id, int Code, const std::string& Text);
        /** Sends a notification. */
        void Notify(const std::string& Method, nlohmann::json Params);
        /** One page of Items starting at the params' cursor; false (and an error sent) for a bad cursor. */
        bool Paginate(const nlohmann::json& Id, const nlohmann::json& Params, std::size_t Total, std::size_t& OutBegin, std::size_t& OutEnd,
                      std::optional<std::string>& OutNextCursor);
        /** Runs Work on the pool as request Id, with cancellation and the in-flight cap. */
        void RunAsync(const nlohmann::json& Id, std::function<void(std::stop_token, const nlohmann::json& Id)> Work);
        /** tools/call body. */
        void CallTool(const nlohmann::json& Id, const nlohmann::json& Params);

        /** Identity and limits. */
        McpServerConfig Config;
        /** Tools (not owned). */
        const ToolRegistry& Registry;
        /** Prompts. */
        std::vector<McpPrompt> Prompts;
        /** Resources. */
        McpResourceProvider Resources;
        /** Pool (not owned). */
        TaskPool& Pool;
        /** Output. */
        Sink Out;
        /** Per-connection request limiter. */
        RateLimiter Limiter;

        /** Guards Caller, InFlight and Cancelled. */
        mutable std::mutex Mutex;
        /** Signalled when InFlight shrinks. */
        std::condition_variable Idle;
        /** Caller identity. */
        AiCaller Caller;
        /** In-flight requests by serialised id → their stop source. */
        std::map<std::string, std::stop_source> InFlight;
        /** Set when `initialize` was answered. */
        std::atomic<bool> bInitialized{false};
        /** Set by `notifications/initialized`. */
        std::atomic<bool> bClientReady{false};
    };
} // namespace unsignedhx
