#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "engine/Public/Assistant/SseParser.h"
#include "engine/Public/Core/Result.h"
#include "engine/Public/Net/HttpClient.h"

namespace unsignedhx {
    /** @brief Wire protocol of a provider. */
    enum class AssistantApi : std::uint8_t {
        /** Anthropic Messages API (`POST /v1/messages`, SSE). */
        Anthropic,
        /** OpenAI-compatible Chat Completions (`POST <base>/chat/completions`, SSE): OpenAI, OpenRouter, Ollama `/v1`, LM Studio. */
        OpenAiCompatible,
    };

    /** @brief One configured provider (a preset, possibly with the user's base URL or model). */
    struct AssistantProvider {
        /** App-defined id (`anthropic`, `openai`, `openrouter`, `ollama`, `lmstudio`): `^[a-z0-9_]{1,32}$`. */
        std::string Id;
        /** Name shown in the UI. */
        std::string DisplayName;
        /** Wire protocol. */
        AssistantApi Api = AssistantApi::Anthropic;
        /** Base URL (`https://api.anthropic.com`, `http://127.0.0.1:11434/v1`). Checked by CheckAssistantEndpoint. */
        std::string BaseUrl;
        /** The preset's own base URL; a different BaseUrl is a "custom endpoint" and needs an explicit warning. */
        std::string DefaultBaseUrl;
        /** Model id. Empty = the user must pick one. */
        std::string Model;
        /** Needs an API key. */
        bool bNeedsKey = true;
        /** The provider's data-retention policy page, linked from the consent screen. */
        std::string RetentionPolicyUrl;
    };

    /** @brief One content block of a conversation message. */
    struct ChatBlock {
        /** Block kind. */
        enum class Kind : std::uint8_t {
            /** Plain text. */
            Text,
            /** The model asked for a tool call. */
            ToolUse,
            /** Our answer to a tool call (its content is quoted, untrusted data). */
            ToolResult,
            /** Anthropic thinking / redacted_thinking, passed back unchanged (RawBlock). */
            Thinking,
        };
        /** Kind. */
        Kind Type = Kind::Text;
        /** Text (Text), result JSON text (ToolResult). */
        std::string Text;
        /** Tool call id (ToolUse, ToolResult). */
        std::string ToolUseId;
        /** Tool name (ToolUse). */
        std::string ToolName;
        /** Parsed arguments (ToolUse); null when the model's JSON didn't parse. */
        nlohmann::json Input;
        /** The arguments exactly as streamed (ToolUse), for replay to OpenAI-compatible servers. */
        std::string RawInput;
        /** The result is an error (ToolResult). */
        bool bIsError = false;
        /** The provider's block as received (Thinking), replayed byte-for-byte. */
        nlohmann::json RawBlock;
    };

    /** @brief A conversation message. */
    struct ChatMessage {
        /** Who said it. */
        enum class Role : std::uint8_t { User, Assistant };
        /** Role. */
        Role From = Role::User;
        /** Content blocks. */
        std::vector<ChatBlock> Blocks;
    };

    /** @brief A tool as offered to the model (from ToolRegistry::List: the published contract). */
    struct AssistantToolSpec {
        /** Tool name. */
        std::string Name;
        /** App-written description (states that field values are untrusted data). */
        std::string Description;
        /** JSON Schema of the arguments. */
        nlohmann::json InputSchema;
    };

    /** @brief Everything one model request needs (provider-neutral). */
    struct AssistantRequestSpec {
        /** Provider (URL, model). */
        AssistantProvider Provider;
        /** App-written system prompt. */
        std::string System;
        /** The conversation so far. */
        std::vector<ChatMessage> Messages;
        /** Tools offered (empty = none; Liner Notes narrative offers none). */
        std::vector<AssistantToolSpec> Tools;
        /** Output token cap for this request. */
        int MaxOutputTokens = 4096;
        /** Anthropic: ask for the server-side refusal fallback (`fallbacks: "default"`) on models that support it. */
        bool bServerFallback = true;
    };

    /** @brief What one streamed model response amounted to. */
    struct ModelTurn {
        /** The assistant's blocks in order (text, tool calls, thinking). */
        std::vector<ChatBlock> Blocks;
        /** Normalised stop reason: `end_turn`, `tool_use`, `max_tokens`, `refusal`, `stop_sequence`, `pause_turn`, or the provider's own word. */
        std::string StopReason;
        /** Input tokens billed (0 when the provider didn't say). */
        std::int64_t InputTokens = 0;
        /** Output tokens billed. */
        std::int64_t OutputTokens = 0;
        /** The stream ended properly (message_stop / [DONE]); false = truncated. */
        bool bComplete = false;
    };

    /** @brief Live text as it streams (for the chat bubble). Called on the request thread. */
    using TextDeltaFn = std::function<void(const std::string& Delta)>;

    /**
     * @brief Turns one provider's SSE events into a ModelTurn.
     *
     * Every field from the stream is untrusted: indexes are bounds-checked, sizes capped (64
     * blocks, 256 KB of text, 64 KB per tool input), unknown event and block types ignored. A
     * provider `error` event becomes an Error (RateLimited for rate-limit/overloaded).
     */
    class IStreamDecoder {
    public:
        virtual ~IStreamDecoder() = default;
        /** @brief One SSE event. An error stops the stream. */
        virtual Result<void> OnEvent(const SseEvent& Event) = 0;
        /** @brief The turn so far (call after the stream ends). */
        virtual ModelTurn TakeTurn() = 0;
    };

    /** @brief Builds requests and decoders for one wire protocol. Stateless. */
    class IProviderAdapter {
    public:
        virtual ~IProviderAdapter() = default;
        /**
         * @brief The HTTP request for Spec (streaming, no redirects, timeouts set by the caller).
         * @param Spec What to ask.
         * @param ApiKey Decrypted key, or empty for keyless local servers. Only placed in a header.
         */
        virtual Result<HttpRequest> BuildRequest(const AssistantRequestSpec& Spec, const std::string& ApiKey) const = 0;
        /** @brief A fresh decoder for one response. */
        virtual std::unique_ptr<IStreamDecoder> MakeDecoder(TextDeltaFn OnText) const = 0;
    };

    /** @brief The adapter for a wire protocol. */
    std::unique_ptr<IProviderAdapter> MakeProviderAdapter(AssistantApi Api);

    /** @brief Built-in provider presets (Anthropic, OpenAI, OpenRouter, Ollama, LM Studio). */
    std::vector<AssistantProvider> DefaultAssistantProviders();

    /** @brief The default Anthropic model (current Opus, per the claude-api reference, 2026-11). */
    inline constexpr const char* DefaultAnthropicModel = "claude-opus-5-5";

    /**
     * @brief Transport rule for an assistant endpoint (AI_AND_MCP §3 "Transport"): `https://` to any
     *        host, or plain `http://` only to a literal loopback IP; in local-only mode, loopback
     *        only (http or https). No user info, query or fragment.
     * @return InvalidArgument with a user-facing reason.
     */
    Result<void> CheckAssistantEndpoint(const std::string& BaseUrl, bool bLocalOnly);

    /** @brief True if the URL's host is a literal loopback IP (127.0.0.0/8, [::1]), http or https. */
    bool IsLoopbackEndpoint(const std::string& BaseUrl);
} // namespace unsignedhx
