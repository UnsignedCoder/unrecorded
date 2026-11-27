#include <algorithm>
#include <format>
#include <map>

#include "engine/Public/Assistant/AssistantTypes.h"
#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"

// Anthropic Messages API and OpenAI-compatible Chat Completions over our own HTTP + SSE stack
// (plan 13.7). Request shapes follow the claude-api reference (2026-11: anthropic-version
// 2026-10-21, adaptive thinking on by default, no sampling parameters, `output_config.effort`,
// `fallbacks: "default"` with the server-side-fallback beta) and the OpenAI chat format that
// OpenAI, OpenRouter, Ollama `/v1` and LM Studio all accept.

namespace unsignedhx {

namespace {
    using nlohmann::json;

    /** Caps on what one response may hold (untrusted stream). */
    constexpr std::size_t MaxBlocks = 64;
    constexpr std::size_t MaxTextBytes = 256 * 1024;
    constexpr std::size_t MaxToolInputBytes = 64 * 1024;
    /** JSON limits for one event's data. */
    constexpr JsonLimits EventJsonLimits{.MaxDepth = 64, .MaxBytes = 1024 * 1024};

    std::string TrimSlash(std::string Url) {
        while (!Url.empty() && Url.back() == '/') {
            Url.pop_back();
        }
        return Url;
    }

    std::string StringAt(const json& Object, const char* Key) {
        if (!Object.is_object()) {
            return {};
        }
        const auto It = Object.find(Key);
        return (It != Object.end() && It->is_string()) ? It->get<std::string>() : std::string{};
    }

    std::int64_t IntAt(const json& Object, const char* Key) {
        if (!Object.is_object()) {
            return 0;
        }
        const auto It = Object.find(Key);
        return (It != Object.end() && It->is_number_integer()) ? std::max<std::int64_t>(0, It->get<std::int64_t>()) : 0;
    }

    /** Provider error type → our error. Rate-limit and overload are retryable (RateLimited). */
    Error ProviderError(const std::string& Type, const std::string& Message) {
        const bool bBusy = Type == "rate_limit_error" || Type == "overloaded_error" || Type == "rate_limit_exceeded";
        // The provider's message is untrusted text: keep it short and single-line.
        std::string Clean;
        for (const char C : Message.substr(0, 300)) {
            Clean += (static_cast<unsigned char>(C) < 0x20) ? ' ' : C;
        }
        return Error{bBusy ? ErrorCode::RateLimited : ErrorCode::HttpError, std::format("provider error {}: {}", Type.substr(0, 64), Clean)};
    }

    /** Parses accumulated tool arguments; null on failure (the session answers with an error result). */
    json ParseToolInput(const std::string& Raw) {
        if (Raw.empty()) {
            return json::object();
        }
        Result<json> Parsed = ParseJson(Raw, JsonLimits{.MaxDepth = 32, .MaxBytes = MaxToolInputBytes});
        return (Parsed && Parsed->is_object()) ? *Parsed : json(nullptr);
    }

    // --- Anthropic ---

    /** Models that accept `fallbacks: "default"` (claude-api reference, 2026-11). */
    bool SupportsServerFallback(const std::string& Model) {
        return Model == "claude-opus-5-5" || Model == "claude-opus-5" || Model == "claude-fable-5-1" || Model == "claude-sonnet-5-5";
    }

    class AnthropicDecoder final : public IStreamDecoder {
    public:
        explicit AnthropicDecoder(TextDeltaFn InOnText) : OnText(std::move(InOnText)) {}

        Result<void> OnEvent(const SseEvent& Event) override {
            if (Event.Event == "ping") {
                return {};
            }
            Result<json> Parsed = ParseJson(Event.Data, EventJsonLimits);
            if (!Parsed || !Parsed->is_object()) {
                return MakeError(ErrorCode::ParseError, "malformed event from the provider");
            }
            const json& Data = *Parsed;
            const std::string Type = StringAt(Data, "type");
            if (Type == "error") {
                const json Err = Data.value("error", json::object());
                return std::unexpected(ProviderError(StringAt(Err, "type"), StringAt(Err, "message")));
            }
            if (Type == "message_start") {
                const json Message = Data.value("message", json::object());
                const json Usage = Message.is_object() ? Message.value("usage", json::object()) : json::object();
                Turn.InputTokens = IntAt(Usage, "input_tokens") + IntAt(Usage, "cache_creation_input_tokens") + IntAt(Usage, "cache_read_input_tokens");
                Turn.OutputTokens = IntAt(Usage, "output_tokens");
                return {};
            }
            if (Type == "content_block_start") {
                const std::int64_t Index = IntAt(Data, "index");
                const json Block = Data.value("content_block", json::object());
                if (static_cast<std::size_t>(Index) != Turn.Blocks.size() || Turn.Blocks.size() >= MaxBlocks || !Block.is_object()) {
                    return MakeError(ErrorCode::ParseError, "unexpected content block index from the provider");
                }
                ChatBlock Out;
                const std::string Kind = StringAt(Block, "type");
                if (Kind == "text") {
                    Out.Type = ChatBlock::Kind::Text;
                    Out.Text = StringAt(Block, "text");
                } else if (Kind == "tool_use") {
                    Out.Type = ChatBlock::Kind::ToolUse;
                    Out.ToolUseId = StringAt(Block, "id").substr(0, 128);
                    Out.ToolName = StringAt(Block, "name").substr(0, 64);
                } else if (Kind == "thinking" || Kind == "redacted_thinking") {
                    Out.Type = ChatBlock::Kind::Thinking;
                    Out.RawBlock = Block; // completed by deltas, replayed unchanged
                } else {
                    // Server tool or a new block type: kept as raw so indexes stay aligned, never shown.
                    Out.Type = ChatBlock::Kind::Thinking;
                    Out.RawBlock = Block;
                }
                Turn.Blocks.push_back(std::move(Out));
                return {};
            }
            if (Type == "content_block_delta") {
                const std::int64_t Index = IntAt(Data, "index");
                if (static_cast<std::size_t>(Index) >= Turn.Blocks.size()) {
                    return MakeError(ErrorCode::ParseError, "delta for an unknown content block");
                }
                ChatBlock& Block = Turn.Blocks[static_cast<std::size_t>(Index)];
                const json Delta = Data.value("delta", json::object());
                const std::string Kind = StringAt(Delta, "type");
                if (Kind == "text_delta" && Block.Type == ChatBlock::Kind::Text) {
                    const std::string Text = StringAt(Delta, "text");
                    if ((TextBytes += Text.size()) > MaxTextBytes) {
                        return MakeError(ErrorCode::IoError, "the response text exceeded its cap");
                    }
                    Block.Text += Text;
                    if (OnText) {
                        OnText(Text);
                    }
                } else if (Kind == "input_json_delta" && Block.Type == ChatBlock::Kind::ToolUse) {
                    const std::string Part = StringAt(Delta, "partial_json");
                    if (Block.RawInput.size() + Part.size() > MaxToolInputBytes) {
                        return MakeError(ErrorCode::IoError, "a tool call's arguments exceeded their cap");
                    }
                    Block.RawInput += Part;
                } else if ((Kind == "thinking_delta" || Kind == "signature_delta") && Block.Type == ChatBlock::Kind::Thinking && Block.RawBlock.is_object()) {
                    const char* Field = Kind == "thinking_delta" ? "thinking" : "signature";
                    const std::string Part = StringAt(Delta, Field);
                    if ((ThinkingBytes += Part.size()) > 4 * MaxTextBytes) {
                        return MakeError(ErrorCode::IoError, "thinking exceeded its cap");
                    }
                    json& Target = Block.RawBlock[Field];
                    Target = (Target.is_string() ? Target.get<std::string>() : std::string{}) + Part;
                }
                return {};
            }
            if (Type == "content_block_stop") {
                const std::int64_t Index = IntAt(Data, "index");
                if (static_cast<std::size_t>(Index) < Turn.Blocks.size()) {
                    ChatBlock& Block = Turn.Blocks[static_cast<std::size_t>(Index)];
                    if (Block.Type == ChatBlock::Kind::ToolUse) {
                        Block.Input = ParseToolInput(Block.RawInput);
                    }
                }
                return {};
            }
            if (Type == "message_delta") {
                const json Delta = Data.value("delta", json::object());
                if (const std::string Stop = StringAt(Delta, "stop_reason"); !Stop.empty()) {
                    Turn.StopReason = Stop.substr(0, 64);
                }
                const json Usage = Data.value("usage", json::object());
                if (const std::int64_t Out = IntAt(Usage, "output_tokens"); Out > 0) {
                    Turn.OutputTokens = Out; // cumulative
                }
                return {};
            }
            if (Type == "message_stop") {
                Turn.bComplete = true;
            }
            return {};
        }

        ModelTurn TakeTurn() override {
            for (ChatBlock& Block : Turn.Blocks) {
                if (Block.Type == ChatBlock::Kind::ToolUse && Block.Input.is_null() && !Block.RawInput.empty()) {
                    Block.Input = ParseToolInput(Block.RawInput);
                } else if (Block.Type == ChatBlock::Kind::ToolUse && Block.RawInput.empty()) {
                    Block.Input = json::object();
                }
            }
            return std::move(Turn);
        }

    private:
        TextDeltaFn OnText;
        ModelTurn Turn;
        std::size_t TextBytes = 0;
        std::size_t ThinkingBytes = 0;
    };

    class AnthropicAdapter final : public IProviderAdapter {
    public:
        Result<HttpRequest> BuildRequest(const AssistantRequestSpec& Spec, const std::string& ApiKey) const override {
            if (Spec.Provider.Model.empty()) {
                return MakeError(ErrorCode::InvalidArgument, "pick a model first");
            }
            json Messages = json::array();
            for (const ChatMessage& M : Spec.Messages) {
                json Content = json::array();
                for (const ChatBlock& B : M.Blocks) {
                    switch (B.Type) {
                        case ChatBlock::Kind::Text:
                            if (!B.Text.empty()) {
                                Content.push_back({{"type", "text"}, {"text", B.Text}});
                            }
                            break;
                        case ChatBlock::Kind::ToolUse:
                            Content.push_back({{"type", "tool_use"}, {"id", B.ToolUseId}, {"name", B.ToolName}, {"input", B.Input.is_object() ? B.Input : json::object()}});
                            break;
                        case ChatBlock::Kind::ToolResult:
                            Content.push_back({{"type", "tool_result"}, {"tool_use_id", B.ToolUseId}, {"content", B.Text}, {"is_error", B.bIsError}});
                            break;
                        case ChatBlock::Kind::Thinking:
                            if (B.RawBlock.is_object()) {
                                Content.push_back(B.RawBlock);
                            }
                            break;
                    }
                }
                if (!Content.empty()) {
                    Messages.push_back({{"role", M.From == ChatMessage::Role::User ? "user" : "assistant"}, {"content", std::move(Content)}});
                }
            }
            json Body = {{"model", Spec.Provider.Model}, {"max_tokens", Spec.MaxOutputTokens}, {"stream", true},
                         {"system", Spec.System}, {"messages", std::move(Messages)},
                         // Chat: a moderate effort keeps answers quick and cheap; thinking stays adaptive (default).
                         {"output_config", {{"effort", "medium"}}}};
            if (!Spec.Tools.empty()) {
                json Tools = json::array();
                for (const AssistantToolSpec& T : Spec.Tools) {
                    // eager_input_streaming: inputs arrive unvalidated; ToolRegistry validates every call.
                    Tools.push_back({{"name", T.Name}, {"description", T.Description}, {"input_schema", T.InputSchema}, {"eager_input_streaming", true}});
                }
                Body["tools"] = std::move(Tools);
            }
            HttpRequest Request;
            Request.Method = HttpMethod::Post;
            Request.Url = TrimSlash(Spec.Provider.BaseUrl) + "/v1/messages";
            Request.Headers["Content-Type"] = "application/json";
            Request.Headers["Accept"] = "text/event-stream";
            Request.Headers["anthropic-version"] = "2026-10-21";
            if (Spec.bServerFallback && SupportsServerFallback(Spec.Provider.Model)) {
                Request.Headers["anthropic-beta"] = "server-side-fallback-2026-07-01";
                Body["fallbacks"] = "default";
            }
            if (!ApiKey.empty()) {
                Request.Headers["x-api-key"] = ApiKey;
            }
            Request.Body = Body.dump();
            return Request;
        }

        std::unique_ptr<IStreamDecoder> MakeDecoder(TextDeltaFn OnText) const override { return std::make_unique<AnthropicDecoder>(std::move(OnText)); }
    };

    // --- OpenAI-compatible ---

    class OpenAiDecoder final : public IStreamDecoder {
    public:
        explicit OpenAiDecoder(TextDeltaFn InOnText) : OnText(std::move(InOnText)) {}

        Result<void> OnEvent(const SseEvent& Event) override {
            if (Event.Data == "[DONE]") {
                Turn.bComplete = true;
                return {};
            }
            Result<json> Parsed = ParseJson(Event.Data, EventJsonLimits);
            if (!Parsed || !Parsed->is_object()) {
                return MakeError(ErrorCode::ParseError, "malformed event from the provider");
            }
            const json& Data = *Parsed;
            if (const auto Err = Data.find("error"); Err != Data.end() && Err->is_object()) {
                std::string Type = StringAt(*Err, "type");
                if (Type.empty()) {
                    Type = StringAt(*Err, "code");
                }
                return std::unexpected(ProviderError(Type.empty() ? "error" : Type, StringAt(*Err, "message")));
            }
            if (const auto Usage = Data.find("usage"); Usage != Data.end() && Usage->is_object()) {
                Turn.InputTokens = IntAt(*Usage, "prompt_tokens");
                Turn.OutputTokens = IntAt(*Usage, "completion_tokens");
            }
            const auto Choices = Data.find("choices");
            if (Choices == Data.end() || !Choices->is_array() || Choices->empty() || !(*Choices)[0].is_object()) {
                return {};
            }
            const json& Choice = (*Choices)[0];
            const json Delta = Choice.value("delta", json::object());
            if (const std::string Text = StringAt(Delta, "content"); !Text.empty()) {
                if ((TextBytes += Text.size()) > MaxTextBytes) {
                    return MakeError(ErrorCode::IoError, "the response text exceeded its cap");
                }
                if (TextIndex < 0) {
                    if (Turn.Blocks.size() >= MaxBlocks) {
                        return MakeError(ErrorCode::IoError, "too many content blocks");
                    }
                    TextIndex = static_cast<int>(Turn.Blocks.size());
                    Turn.Blocks.push_back(ChatBlock{.Type = ChatBlock::Kind::Text});
                }
                Turn.Blocks[static_cast<std::size_t>(TextIndex)].Text += Text;
                if (OnText) {
                    OnText(Text);
                }
            }
            if (const auto Calls = Delta.find("tool_calls"); Calls != Delta.end() && Calls->is_array()) {
                for (const json& Call : *Calls) {
                    if (!Call.is_object()) {
                        continue;
                    }
                    const std::int64_t Index = IntAt(Call, "index");
                    if (Index >= static_cast<std::int64_t>(MaxBlocks)) {
                        return MakeError(ErrorCode::ParseError, "tool call index out of range");
                    }
                    auto [It, bNew] = ToolSlots.try_emplace(Index, -1);
                    if (bNew) {
                        if (Turn.Blocks.size() >= MaxBlocks) {
                            return MakeError(ErrorCode::IoError, "too many content blocks");
                        }
                        It->second = static_cast<int>(Turn.Blocks.size());
                        Turn.Blocks.push_back(ChatBlock{.Type = ChatBlock::Kind::ToolUse});
                    }
                    ChatBlock& Block = Turn.Blocks[static_cast<std::size_t>(It->second)];
                    if (const std::string Id = StringAt(Call, "id"); !Id.empty()) {
                        Block.ToolUseId = Id.substr(0, 128);
                    }
                    const json Function = Call.value("function", json::object());
                    if (const std::string Name = StringAt(Function, "name"); !Name.empty()) {
                        Block.ToolName = Name.substr(0, 64);
                    }
                    const std::string Part = StringAt(Function, "arguments");
                    if (Block.RawInput.size() + Part.size() > MaxToolInputBytes) {
                        return MakeError(ErrorCode::IoError, "a tool call's arguments exceeded their cap");
                    }
                    Block.RawInput += Part;
                }
            }
            if (const std::string Finish = StringAt(Choice, "finish_reason"); !Finish.empty()) {
                // Normalise to the Anthropic words the session checks.
                Turn.StopReason = Finish == "stop" ? "end_turn" : Finish == "tool_calls" ? "tool_use" : Finish == "length" ? "max_tokens"
                                : Finish == "content_filter" ? "refusal" : Finish.substr(0, 64);
            }
            return {};
        }

        ModelTurn TakeTurn() override {
            int Serial = 0;
            for (ChatBlock& Block : Turn.Blocks) {
                if (Block.Type == ChatBlock::Kind::ToolUse) {
                    Block.Input = ParseToolInput(Block.RawInput);
                    if (Block.ToolUseId.empty()) {
                        Block.ToolUseId = std::format("call_{}", Serial); // some local servers omit ids
                    }
                    ++Serial;
                }
            }
            return std::move(Turn);
        }

    private:
        TextDeltaFn OnText;
        ModelTurn Turn;
        int TextIndex = -1;
        std::map<std::int64_t, int> ToolSlots;
        std::size_t TextBytes = 0;
    };

    class OpenAiAdapter final : public IProviderAdapter {
    public:
        Result<HttpRequest> BuildRequest(const AssistantRequestSpec& Spec, const std::string& ApiKey) const override {
            if (Spec.Provider.Model.empty()) {
                return MakeError(ErrorCode::InvalidArgument, "pick a model first");
            }
            json Messages = json::array({{{"role", "system"}, {"content", Spec.System}}});
            for (const ChatMessage& M : Spec.Messages) {
                if (M.From == ChatMessage::Role::User) {
                    std::string Text;
                    for (const ChatBlock& B : M.Blocks) {
                        if (B.Type == ChatBlock::Kind::ToolResult) {
                            Messages.push_back({{"role", "tool"}, {"tool_call_id", B.ToolUseId}, {"content", B.Text}});
                        } else if (B.Type == ChatBlock::Kind::Text) {
                            Text += B.Text;
                        }
                    }
                    if (!Text.empty()) {
                        Messages.push_back({{"role", "user"}, {"content", Text}});
                    }
                    continue;
                }
                std::string Text;
                json Calls = json::array();
                for (const ChatBlock& B : M.Blocks) {
                    if (B.Type == ChatBlock::Kind::Text) {
                        Text += B.Text;
                    } else if (B.Type == ChatBlock::Kind::ToolUse) {
                        const std::string Arguments = !B.RawInput.empty() ? B.RawInput : (B.Input.is_object() ? B.Input.dump() : "{}");
                        Calls.push_back({{"id", B.ToolUseId}, {"type", "function"}, {"function", {{"name", B.ToolName}, {"arguments", Arguments}}}});
                    }
                }
                json Out = {{"role", "assistant"}, {"content", Text.empty() ? json(nullptr) : json(Text)}};
                if (!Calls.empty()) {
                    Out["tool_calls"] = std::move(Calls);
                }
                Messages.push_back(std::move(Out));
            }
            json Body = {{"model", Spec.Provider.Model}, {"stream", true}, {"messages", std::move(Messages)}, {"stream_options", {{"include_usage", true}}}};
            // api.openai.com wants max_completion_tokens; most compatible servers still read max_tokens.
            Body[Spec.Provider.BaseUrl.starts_with("https://api.openai.com") ? "max_completion_tokens" : "max_tokens"] = Spec.MaxOutputTokens;
            if (!Spec.Tools.empty()) {
                json Tools = json::array();
                for (const AssistantToolSpec& T : Spec.Tools) {
                    Tools.push_back({{"type", "function"}, {"function", {{"name", T.Name}, {"description", T.Description}, {"parameters", T.InputSchema}}}});
                }
                Body["tools"] = std::move(Tools);
            }
            HttpRequest Request;
            Request.Method = HttpMethod::Post;
            Request.Url = TrimSlash(Spec.Provider.BaseUrl) + "/chat/completions";
            Request.Headers["Content-Type"] = "application/json";
            Request.Headers["Accept"] = "text/event-stream";
            if (!ApiKey.empty()) {
                Request.Headers["Authorization"] = "Bearer " + ApiKey;
            }
            Request.Body = Body.dump();
            return Request;
        }

        std::unique_ptr<IStreamDecoder> MakeDecoder(TextDeltaFn OnText) const override { return std::make_unique<OpenAiDecoder>(std::move(OnText)); }
    };
} // namespace

std::unique_ptr<IProviderAdapter> MakeProviderAdapter(const AssistantApi Api) {
    switch (Api) {
        case AssistantApi::Anthropic:        return std::make_unique<AnthropicAdapter>();
        case AssistantApi::OpenAiCompatible: return std::make_unique<OpenAiAdapter>();
    }
    return std::make_unique<AnthropicAdapter>();
}

std::vector<AssistantProvider> DefaultAssistantProviders() {
    return {
        {.Id = "anthropic", .DisplayName = "Anthropic (Claude)", .Api = AssistantApi::Anthropic, .BaseUrl = "https://api.anthropic.com",
         .DefaultBaseUrl = "https://api.anthropic.com", .Model = DefaultAnthropicModel, .bNeedsKey = true,
         .RetentionPolicyUrl = "https://privacy.anthropic.com"},
        {.Id = "openai", .DisplayName = "OpenAI", .Api = AssistantApi::OpenAiCompatible, .BaseUrl = "https://api.openai.com/v1",
         .DefaultBaseUrl = "https://api.openai.com/v1", .Model = "", .bNeedsKey = true, .RetentionPolicyUrl = "https://openai.com/policies"},
        {.Id = "openrouter", .DisplayName = "OpenRouter", .Api = AssistantApi::OpenAiCompatible, .BaseUrl = "https://openrouter.ai/api/v1",
         .DefaultBaseUrl = "https://openrouter.ai/api/v1", .Model = "", .bNeedsKey = true, .RetentionPolicyUrl = "https://openrouter.ai/privacy"},
        {.Id = "ollama", .DisplayName = "Ollama (this computer)", .Api = AssistantApi::OpenAiCompatible, .BaseUrl = "http://127.0.0.1:11434/v1",
         .DefaultBaseUrl = "http://127.0.0.1:11434/v1", .Model = "", .bNeedsKey = false, .RetentionPolicyUrl = ""},
        {.Id = "lmstudio", .DisplayName = "LM Studio (this computer)", .Api = AssistantApi::OpenAiCompatible, .BaseUrl = "http://127.0.0.1:1234/v1",
         .DefaultBaseUrl = "http://127.0.0.1:1234/v1", .Model = "", .bNeedsKey = false, .RetentionPolicyUrl = ""},
    };
}

bool IsLoopbackEndpoint(const std::string& BaseUrl) {
    if (HttpClient::IsLoopbackHttpUrl(BaseUrl)) {
        return true;
    }
    return BaseUrl.starts_with("https://") && HttpClient::IsLoopbackHttpUrl("http://" + BaseUrl.substr(8));
}

Result<void> CheckAssistantEndpoint(const std::string& BaseUrl, const bool bLocalOnly) {
    if (BaseUrl.size() > 512 || BaseUrl.find_first_of(" \t\r\n\\") != std::string::npos) {
        return MakeError(ErrorCode::InvalidArgument, "the address has spaces or backslashes");
    }
    const std::size_t Scheme = BaseUrl.find("://");
    if (Scheme == std::string::npos) {
        return MakeError(ErrorCode::InvalidArgument, "the address needs https://");
    }
    const std::string Rest = BaseUrl.substr(Scheme + 3);
    const std::string Authority = Rest.substr(0, Rest.find('/'));
    if (Authority.empty() || Authority.find('@') != std::string::npos) {
        return MakeError(ErrorCode::InvalidArgument, "the address has no host, or has a user name in it");
    }
    if (BaseUrl.find_first_of("?#") != std::string::npos) {
        return MakeError(ErrorCode::InvalidArgument, "the address can't have a query or fragment");
    }
    const bool bLoopback = IsLoopbackEndpoint(BaseUrl);
    if (bLocalOnly && !bLoopback) {
        return MakeError(ErrorCode::InvalidArgument, "local-only mode allows this computer only (127.0.0.1 or [::1])");
    }
    if (BaseUrl.starts_with("https://") || (BaseUrl.starts_with("http://") && bLoopback)) {
        return {};
    }
    return MakeError(ErrorCode::InvalidArgument, "only https://, or http:// to 127.0.0.1 / [::1] for a model on this computer");
}

} // namespace unsignedhx
