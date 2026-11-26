#pragma once
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/Public/Core/Result.h"

namespace unsignedhx {
    class SchemaValidator;

    /** @brief Who is calling a tool. Both kinds go through the same registry and the same ConsentGate. */
    enum class AiCallerKind : std::uint8_t {
        /** An external MCP client connected through `unrecorded-mcp.exe` and paired by the user. */
        External,
        /** The built-in assistant (Phase 13.7), running in the app process. */
        Assistant,
    };

    /**
     * @brief The identity of an AI caller, as the app verified it.
     *
     * For an external client the identity comes from the pairing record, which binds a credential
     * to the **verified parent process** of the shim (image path and Authenticode signer).
     * `clientInfo.name` from `initialize` is self-reported and only ever a display hint
     * (`SelfReportedName`). Consent prompts and the activity log show `DisplayName`, which the app
     * built from the verified identity, never from the self-reported name.
     *
     * @see docs/ai/AI_AND_MCP.md "Transport and pairing", ADR-0013
     */
    struct AiCaller {
        /** Stable id: the pairing id for external clients, `assistant:<provider>` for the built-in assistant. */
        std::string ClientId;
        /** Name shown to the user (verified parent image's file name, or "Unrecorded assistant"). */
        std::string DisplayName;
        /** Verified parent image path (external clients); empty for the assistant. */
        std::string VerifiedImage;
        /** Verified Authenticode signer subject, or "unsigned". Empty for the assistant. */
        std::string VerifiedSigner;
        /** `clientInfo.name` as the client sent it: a hint, never trusted. */
        std::string SelfReportedName;
        /** External client or built-in assistant. */
        AiCallerKind Kind = AiCallerKind::External;
    };

    /** @brief Progress callback for slow tools: (progress, total or 0 when unknown, message). */
    using ToolProgressFn = std::function<void(double Progress, double Total, const std::string& Message)>;

    /**
     * @brief Everything a tool handler gets besides its arguments.
     *
     * Handlers run on a TaskPool worker (never the GUI thread). They must honour `Cancel`
     * (`notifications/cancelled`, "Disconnect all AI", app shutdown) and stop InnerTube work when
     * it fires.
     */
    struct ToolCallContext {
        /** Verified caller identity. */
        AiCaller Caller;
        /** Fires when the call is cancelled. */
        std::stop_token Cancel;
        /** Reports progress; a no-op when the client sent no progress token. Never null. */
        ToolProgressFn Progress = [](double, double, const std::string&) {};
        /**
         * Per-turn counter key for per-turn caps (search_catalog). External clients have no turns,
         * so the MCP session uses one key per minute window; the assistant passes its turn id.
         */
        std::string TurnId;
    };

    /**
     * @brief A tool's result, before it is framed as an MCP `CallToolResult`.
     *
     * `Structured` is the `structuredContent` and is validated against the tool's `outputSchema`
     * before it leaves the registry. The MCP layer also serialises it as the single text content
     * block (spec: "SHOULD also return the serialized JSON in a TextContent block").
     * Third-party strings appear only inside `Structured`, already sanitised (OutputSanitizer).
     */
    struct ToolResult {
        /** The structured result (an object). Empty object when bIsError. */
        nlohmann::json Structured = nlohmann::json::object();
        /** A tool execution error (MCP `isError: true`). The model may see it and retry. */
        bool bIsError = false;
        /** App-written error text for `isError` results. Never contains third-party strings. */
        std::string ErrorText;

        /** @brief Shorthand for an `isError` result with app-written text. */
        static ToolResult Failure(std::string Text) {
            ToolResult R;
            R.bIsError = true;
            R.ErrorText = std::move(Text);
            return R;
        }
    };

    /**
     * @brief MCP tool annotations. Set correctly, but they are **hints for clients, not controls**:
     *        the ConsentGate decides what a write may do, whatever a client believes.
     */
    struct ToolAnnotations {
        /** `readOnlyHint`. */
        bool bReadOnly = true;
        /** `destructiveHint` (only meaningful when not read-only). */
        bool bDestructive = false;
        /** `idempotentHint`. */
        bool bIdempotent = true;
        /** `openWorldHint`: the tool reaches YouTube Music (search, related). */
        bool bOpenWorld = false;
    };

    /** @brief Read tools return data; write tools change app state and must pass the ConsentGate. */
    enum class ToolKind : std::uint8_t { Read, Write };

    /** @brief The handler: validated arguments in, result out. Errors become JSON-RPC internal errors. */
    using ToolHandler = std::function<Result<ToolResult>(const nlohmann::json& Arguments, const ToolCallContext& Context)>;

    /**
     * @brief One tool: its published contract plus its handler.
     *
     * `InputSchema` is the exact schema published as `inputSchema`, and the same document is what
     * valijson validates arguments against (AI_AND_MCP M2), so the published contract and the
     * check can't drift apart. `Description` must say that field values are untrusted data.
     */
    struct ToolDefinition {
        /** Tool name (`get_top_artists`, `queue_add`, ...): `^[a-z_]{1,64}$`. */
        std::string Name;
        /** Human title. */
        std::string Title;
        /** Description for the model. App-written; includes the untrusted-data notice. */
        std::string Description;
        /** JSON Schema (object) for the arguments. `additionalProperties: false`. */
        nlohmann::json InputSchema;
        /** JSON Schema (object) for `structuredContent`. */
        nlohmann::json OutputSchema;
        /** Hints published as `annotations`. */
        ToolAnnotations Annotations;
        /** Read or write. Write tools are expected to call ConsentGate::RequestWrite. */
        ToolKind Kind = ToolKind::Read;
        /** The implementation. */
        ToolHandler Handler;
    };

    /**
     * @brief The one tool layer every AI caller uses: external MCP clients (through McpSession) and
     *        the built-in assistant (13.7) call the same registry.
     *
     * Call() does, in order:
     * 1. find the tool (unknown name → NotFound; MCP maps it to −32602)
     * 2. validate the arguments with valijson against the published `inputSchema`; a violation is
     *    returned as an `isError` ToolResult naming the failing paths (2025-11-25: input
     *    validation errors are tool execution errors, so the model can correct itself)
     * 3. run the handler (write tools ask the ConsentGate inside their handler)
     * 4. validate `structuredContent` against `outputSchema` (a mismatch is our bug: it becomes
     *    an `isError` result, never unvalidated output), and cap its serialised size (~8 KB)
     *
     * @note Thread-safe: registration happens at startup; List/Call take a shared snapshot.
     * @see docs/ai/AI_AND_MCP.md "Tools (MVP)", ConsentGate
     */
    class ToolRegistry {
    public:
        /** @brief A tool as published (no handler), for `tools/list` and the assistant's tool list. */
        struct PublishedTool {
            /** Tool name. */
            std::string Name;
            /** Human title. */
            std::string Title;
            /** Description. */
            std::string Description;
            /** inputSchema. */
            nlohmann::json InputSchema;
            /** outputSchema. */
            nlohmann::json OutputSchema;
            /** Annotations. */
            ToolAnnotations Annotations;
            /** Read or write. */
            ToolKind Kind = ToolKind::Read;
        };

        /** @brief Largest serialised `structuredContent` a tool may return (AI_AND_MCP M1: about 8 KB). */
        static constexpr std::size_t MaxResultBytes = 8 * 1024;

        ToolRegistry();
        ~ToolRegistry();
        ToolRegistry(const ToolRegistry&) = delete;
        ToolRegistry& operator=(const ToolRegistry&) = delete;

        /**
         * @brief Adds a tool. Compiles both schemas once.
         * @param Definition The tool; its name must be unique and match `^[a-z_]{1,64}$`.
         * @return InvalidArgument for a bad or duplicate name, SchemaViolation for a bad schema.
         */
        Result<void> Register(ToolDefinition Definition);

        /** @brief Every tool, sorted by name (stable order for pagination and golden transcripts). */
        std::vector<PublishedTool> List() const;

        /** @brief One tool's published form, or nullopt. */
        std::optional<PublishedTool> Find(const std::string& Name) const;

        /**
         * @brief Validates and runs a tool (see the class comment for the steps).
         * @param Name Tool name.
         * @param Arguments The `arguments` object (a missing one is passed as `{}`).
         * @param Context Caller, cancellation, progress.
         * @return The result (possibly `isError`), NotFound for an unknown tool, Cancelled when
         *         the call was cancelled, or the handler's error.
         */
        Result<ToolResult> Call(const std::string& Name, const nlohmann::json& Arguments, const ToolCallContext& Context) const;

    private:
        /** A registered tool with its compiled validators. */
        struct Entry;

        /** Guards Tools. */
        mutable std::mutex Mutex;
        /** Tools by name. Entries are shared so a Call() can run without holding Mutex. */
        std::map<std::string, std::shared_ptr<const Entry>> Tools;
    };
} // namespace unsignedhx
