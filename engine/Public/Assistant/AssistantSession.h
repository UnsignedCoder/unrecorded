#pragma once
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <stop_token>
#include <string>
#include <vector>

#include "engine/Public/Assistant/AssistantTypes.h"
#include "engine/Public/Assistant/SpendLedger.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Mcp/ToolRegistry.h"
#include "engine/Public/Net/HttpClient.h"

namespace unsignedhx {
    /**
     * @brief The assistant's only way to act: the shared tool layer.
     *
     * Production is RegistryAssistantTools (a thin adapter over the one ToolRegistry that external
     * MCP clients use, so write tools go through the same ConsentGate inside their handlers;
     * AI_AND_MCP §3 "The assistant goes through the same ConsentGate"). There is deliberately no
     * other path from the assistant to the queue, playback, settings or the account.
     */
    class IAssistantTools {
    public:
        virtual ~IAssistantTools() = default;
        /** @brief Tools to offer the model (the published contracts). */
        virtual std::vector<ToolRegistry::PublishedTool> List() const = 0;
        /** @brief Runs one tool call (validated, consent-gated for writes, sanitised output). */
        virtual Result<ToolResult> Call(const std::string& Name, const nlohmann::json& Arguments, const ToolCallContext& Context) const = 0;
    };

    /** @brief Loop, token and time limits (AI_AND_MCP §3 "Cost and loop controls"). */
    struct AssistantLimits {
        /** Tool calls per user turn (the audit's cap: 8). */
        int MaxToolCallsPerTurn = 8;
        /** Model requests per user turn (tool round trips + the final answer). */
        int MaxRequestsPerTurn = 10;
        /** Input + output tokens per user turn, summed over its requests. */
        std::int64_t MaxTokensPerTurn = 200'000;
        /** Output tokens per request. */
        int MaxOutputTokens = 4096;
        /** Connect timeout (10 s). */
        std::chrono::milliseconds ConnectTimeout{10'000};
        /** Stream idle timeout (60 s). */
        std::chrono::milliseconds IdleTimeout{60'000};
        /** Whole-request timeout. */
        std::chrono::milliseconds RequestTimeout{10 * 60'000};
        /** Retries after 429 / 529 / 503 (honouring retry-after). */
        int MaxRetries = 2;
        /** Longest retry-after we wait. */
        std::chrono::seconds MaxRetryAfter{60};
        /** Messages kept in the conversation (older turns are dropped at a user-turn boundary). */
        std::size_t MaxHistoryMessages = 40;
    };

    /** @brief Something the UI shows while a turn runs. Called on the worker thread. */
    struct AssistantTurnEvent {
        /** What happened. */
        enum class Kind : std::uint8_t { TextDelta, ToolStarted, ToolFinished, Notice };
        /** Kind. */
        Kind Type = Kind::TextDelta;
        /** Text delta (raw model text: render with SafeMarkdown), tool name, or an app-written notice. */
        std::string Text;
        /** ToolFinished: the tool returned an error or was refused. */
        bool bIsError = false;
    };

    /** @brief How a user turn ended. */
    struct AssistantTurnOutcome {
        /** The assistant's final text (raw: render with SafeMarkdown). */
        std::string Text;
        /** Last stop reason. */
        std::string StopReason;
        /** Tool calls run this turn. */
        int ToolCalls = 0;
        /** Model requests sent this turn. */
        int Requests = 0;
        /** Tokens this turn. */
        std::int64_t InputTokens = 0;
        std::int64_t OutputTokens = 0;
        /** App-written note when a limit ended the turn early (tool cap, token cap, refusal). */
        std::string Notice;
    };

    /**
     * @brief One assistant conversation (plan 13.7): the request → stream → tools → request loop.
     *
     * Per request: the spend caps are checked first (hard stop), the provider's endpoint is
     * checked (https, or http to a literal loopback IP; loopback only in local-only mode), the
     * key is decrypted just for that request and wiped after, the request goes out with
     * redirects off, a 10 s connect and 60 s idle timeout, and the SSE body runs through our
     * own capped parser into the provider's decoder.
     *
     * Tool calls: at most MaxToolCallsPerTurn per user turn; every call goes through
     * IAssistantTools (the shared ToolRegistry, so writes meet the ConsentGate) with the caller
     * `assistant:<provider>` and the turn id. Results reach the model only as quoted data
     * (UntrustedText::QuoteForModel). Calls over the cap, and calls with unparsable arguments,
     * are answered with an error result instead of running.
     *
     * Retries: 429, 529 and 503 (and the providers' rate-limit/overloaded stream errors) are
     * retried up to MaxRetries times, waiting `retry-after` (capped) or a backoff, and only if no
     * text was shown yet. The stop token cancels everything, including the wait. A cancel while
     * tools run answers every unfinished call with an error result, so the history the session
     * keeps is still valid for the provider (each tool_use has its tool_result).
     *
     * Spend: the usage a response reported is recorded in the SpendLedger on every path out of
     * a request (error, cancel, cut-off stream, retry), not only for a completed answer.
     *
     * @note Not thread-safe: one turn at a time (the service serialises them).
     */
    class AssistantSession {
    public:
        /** @brief Sends one HTTP request (production: HttpClient::Send on the assistant's own client). */
        using SendFn = std::function<Result<HttpResponse>(const HttpRequest&, const std::stop_token&)>;
        /** @brief Decrypts the provider's key for one request (empty string = keyless local server). */
        using KeyFn = std::function<Result<std::string>()>;
        /** @brief Turn progress for the UI. */
        using EventFn = std::function<void(const AssistantTurnEvent&)>;

        /**
         * @param InProvider The provider (URL, model).
         * @param bInLocalOnly Local-only mode: refuse any non-loopback endpoint.
         * @param InSend HTTP transport.
         * @param InKey Key source.
         * @param InTools The shared tool layer (null = no tools are offered).
         * @param InLedger Spend meter.
         * @param InLimits Limits.
         */
        AssistantSession(AssistantProvider InProvider, bool bInLocalOnly, SendFn InSend, KeyFn InKey, const IAssistantTools* InTools, SpendLedger& InLedger,
                         AssistantLimits InLimits = {});

        /**
         * @brief Runs one user turn to its final answer (or a limit).
         * @param UserText What the user typed (their own words, sent as is; capped at 8 KB).
         * @param Token Cancel (the panel's stop button, closing the panel, shutdown).
         * @param OnEvent Progress for the UI (may be empty).
         */
        Result<AssistantTurnOutcome> RunTurn(const std::string& UserText, const std::stop_token& Token, const EventFn& OnEvent = {});

        /**
         * @brief One tool-less request outside the conversation (Liner Notes narrative): Instruction
         *        is app-written, Data is quoted as untrusted data.
         * @return The model's text (raw).
         */
        Result<std::string> RunOneShot(const std::string& Instruction, const nlohmann::json& Data, const std::stop_token& Token);

        /** @brief The conversation (for the transcript view; never written to disk). */
        const std::vector<ChatMessage>& GetHistory() const { return History; }
        /** @brief Forgets the conversation. */
        void Reset() { History.clear(); }
        /** @brief The provider in use. */
        const AssistantProvider& GetProvider() const { return Provider; }

        /** @brief The app-written system prompt (states the untrusted-data and consent rules). */
        static std::string SystemPrompt();
        /** @brief Caller identity used for tool calls ("assistant:<provider id>"). */
        AiCaller GetCaller() const;

    private:
        /** One model request with retries (never retried once any of the body has arrived). */
        Result<ModelTurn> Request(const AssistantRequestSpec& Spec, const std::stop_token& Token, const EventFn& OnEvent);
        /** Appends a user text block, merging into a trailing user message. */
        void AddUserText(const std::string& Text);
        /** Drops the oldest turns past MaxHistoryMessages, cutting only before a user text message. */
        void TrimHistory();

        /** Provider. */
        AssistantProvider Provider;
        /** Local-only mode. */
        bool bLocalOnly = false;
        /** Transport. */
        SendFn Send;
        /** Key source. */
        KeyFn LoadKey;
        /** Shared tool layer (not owned, may be null). */
        const IAssistantTools* Tools = nullptr;
        /** Spend meter (not owned). */
        SpendLedger& Ledger;
        /** Limits. */
        AssistantLimits Limits;
        /** Adapter for the provider's wire protocol. */
        std::unique_ptr<IProviderAdapter> Adapter;
        /** The conversation. */
        std::vector<ChatMessage> History;
        /** Turn counter (turn ids for per-turn tool caps). */
        std::uint64_t TurnSerial = 0;
    };
} // namespace unsignedhx
