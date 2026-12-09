#include "engine/Public/Mcp/McpServer.h"

#include <algorithm>
#include <charconv>

#include "engine/Public/Core/Json.h"
#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/TaskPool.h"
#include "engine/Public/Mcp/OutputSanitizer.h"

namespace unsignedhx {

namespace {
    using Json = nlohmann::json;

    /** Dumps without throwing on invalid UTF-8 (outputs are sanitised, but a dump must never throw). */
    std::string Dump(const Json& Value) { return Value.dump(-1, ' ', false, Json::error_handler_t::replace); }

    /** A JSON-RPC id must be a string or an integer (MCP: not null). */
    bool IsValidId(const Json& Id) { return Id.is_string() || Id.is_number_integer(); }

    Json AnnotationsJson(const ToolAnnotations& A, const std::string& Title) {
        Json Out = {{"readOnlyHint", A.bReadOnly}, {"idempotentHint", A.bIdempotent}, {"openWorldHint", A.bOpenWorld}};
        if (!A.bReadOnly) {
            Out["destructiveHint"] = A.bDestructive;
        }
        if (!Title.empty()) {
            Out["title"] = Title;
        }
        return Out;
    }

    /** Opaque cursor: a prefix plus the offset. Clients must not parse it; we check it strictly. */
    std::string MakeCursor(const std::size_t Offset) { return "urc1." + std::to_string(Offset); }

    std::optional<std::size_t> ParseCursor(const std::string& Cursor) {
        if (!Cursor.starts_with("urc1.") || Cursor.size() > 16) {
            return std::nullopt;
        }
        std::size_t Offset = 0;
        const char* Begin = Cursor.data() + 5;
        const char* End = Cursor.data() + Cursor.size();
        const auto [Ptr, Ec] = std::from_chars(Begin, End, Offset);
        if (Ec != std::errc{} || Ptr != End || Begin == End) {
            return std::nullopt;
        }
        return Offset;
    }
} // namespace

McpSession::McpSession(McpServerConfig InConfig, const ToolRegistry& InRegistry, std::vector<McpPrompt> InPrompts, McpResourceProvider InResources,
                       TaskPool& InPool, AiCaller InCaller, Sink InSink)
    : Config(std::move(InConfig)), Registry(InRegistry), Prompts(std::move(InPrompts)), Resources(std::move(InResources)), Pool(InPool),
      Out(std::move(InSink)), Limiter(Config.Limits.RequestBurst, Config.Limits.RequestsPerSecond), Caller(std::move(InCaller)) {}

McpSession::~McpSession() {
    CancelAll();
    WaitIdle();
}

AiCaller McpSession::GetCaller() const {
    std::scoped_lock Lock(Mutex);
    return Caller;
}

void McpSession::CancelAll() {
    std::scoped_lock Lock(Mutex);
    for (auto& [Id, Source] : InFlight) {
        Source.request_stop();
    }
}

void McpSession::WaitIdle() {
    std::unique_lock Lock(Mutex);
    Idle.wait(Lock, [this] { return InFlight.empty(); });
}

void McpSession::Reply(const Json& Id, Json Result) {
    Out(Dump(Json{{"jsonrpc", "2.0"}, {"id", Id}, {"result", std::move(Result)}}));
}

void McpSession::ReplyError(const Json& Id, const int Code, const std::string& Text) {
    Out(Dump(Json{{"jsonrpc", "2.0"}, {"id", Id}, {"error", {{"code", Code}, {"message", Text}}}}));
}

void McpSession::Notify(const std::string& Method, Json Params) {
    Out(Dump(Json{{"jsonrpc", "2.0"}, {"method", Method}, {"params", std::move(Params)}}));
}

void McpSession::HandleMessage(const std::string_view Message) {
    if (Message.size() > Config.Limits.MaxMessageBytes) {
        ReplyError(nullptr, McpErrors::InvalidRequest, "Message too large");
        return;
    }
    Result<Json> Parsed = ParseJson(Message, JsonLimits{Config.Limits.MaxDepth, Config.Limits.MaxMessageBytes});
    if (!Parsed) {
        ReplyError(nullptr, McpErrors::ParseError, "Parse error");
        return;
    }
    if (Parsed->is_array()) {
        // JSON-RPC batching was removed from MCP in 2025-06-18; we don't accept it.
        ReplyError(nullptr, McpErrors::InvalidRequest, "Batches are not supported");
        return;
    }
    try {
        Dispatch(*Parsed);
    } catch (const nlohmann::json::exception&) {
        // Wrong types in params reach here (nlohmann throws on a mismatched get); never crash the session.
        const Json& Msg = *Parsed;
        if (Msg.is_object() && Msg.contains("id") && IsValidId(Msg["id"])) {
            ReplyError(Msg["id"], McpErrors::InvalidParams, "Invalid params");
        }
    }
}

void McpSession::Dispatch(const Json& Msg) {
    if (!Msg.is_object()) {
        ReplyError(nullptr, McpErrors::InvalidRequest, "Invalid Request");
        return;
    }
    // Type-checked: value("jsonrpc", "") threw on a number, and the catch in HandleMessage
    // answered -32602 or nothing at all. JSON-RPC 2.0 says -32600, with the id when it can be
    // read (ADR-0236).
    if (const auto Version = Msg.find("jsonrpc"); Version == Msg.end() || !Version->is_string() || Version->get_ref<const std::string&>() != "2.0") {
        const auto RequestId = Msg.find("id");
        ReplyError(RequestId != Msg.end() && IsValidId(*RequestId) ? *RequestId : Json(nullptr), McpErrors::InvalidRequest, "Invalid Request");
        return;
    }
    const bool bHasId = Msg.contains("id");
    if (!Msg.contains("method")) {
        // A response from the client: we never send requests, so there's nothing to match. Ignore.
        return;
    }
    if (!Msg["method"].is_string() || (bHasId && !IsValidId(Msg["id"]))) {
        ReplyError(bHasId && IsValidId(Msg["id"]) ? Msg["id"] : Json(nullptr), McpErrors::InvalidRequest, "Invalid Request");
        return;
    }
    const std::string Method = Msg["method"].get<std::string>();
    const Json Params = Msg.contains("params") ? Msg["params"] : Json::object();
    if (!Params.is_object()) {
        if (bHasId) {
            ReplyError(Msg["id"], McpErrors::InvalidParams, "params must be an object");
        }
        return;
    }

    // --- Notifications ---
    if (!bHasId) {
        if (Method == "notifications/initialized") {
            bClientReady = true;
        } else if (Method == "notifications/cancelled") {
            if (Params.contains("requestId") && IsValidId(Params["requestId"])) {
                std::scoped_lock Lock(Mutex);
                if (const auto It = InFlight.find(Dump(Params["requestId"])); It != InFlight.end()) {
                    It->second.request_stop();
                    YTM_LOG(LogMcp, Info, "Request cancelled by the client");
                }
            }
        }
        // Unknown notifications are ignored (JSON-RPC: no response to notifications).
        return;
    }
    const Json Id = Msg["id"];
    YTM_LOG(LogMcp, Debug, "MCP request {}", Mcp::SanitizeText(Method, 64));

    if (Method == "ping") {
        Reply(Id, Json::object());
        return;
    }
    if (!Limiter.TryAcquire()) {
        ReplyError(Id, McpErrors::LimitExceeded, "Rate limit exceeded; slow down");
        return;
    }
    if (Method == "initialize") {
        if (bInitialized) {
            ReplyError(Id, McpErrors::InvalidRequest, "Already initialized");
            return;
        }
        if (!Params.contains("protocolVersion") || !Params["protocolVersion"].is_string()) {
            ReplyError(Id, McpErrors::InvalidParams, "protocolVersion is required");
            return;
        }
        if (Params.contains("clientInfo") && Params["clientInfo"].is_object() && Params["clientInfo"].contains("name") && Params["clientInfo"]["name"].is_string()) {
            std::scoped_lock Lock(Mutex);
            // Self-reported: a display hint only. Consent and the activity log use the verified identity.
            Caller.SelfReportedName = Mcp::SanitizeText(Params["clientInfo"]["name"].get<std::string>(), 64);
        }
        Json Result = {
            {"protocolVersion", McpProtocolVersion},
            // No sampling/elicitation/roots are *client* capabilities we'd use; we declare only what we serve.
            {"capabilities", {{"tools", {{"listChanged", false}}}, {"resources", {{"subscribe", false}, {"listChanged", false}}}, {"prompts", {{"listChanged", false}}}}},
            {"serverInfo", {{"name", Config.Name}, {"title", Config.Title}, {"version", Config.Version}}},
        };
        if (!Config.Instructions.empty()) {
            Result["instructions"] = Config.Instructions;
        }
        bInitialized = true;
        Reply(Id, std::move(Result));
        return;
    }
    if (!bInitialized) {
        ReplyError(Id, McpErrors::NotInitialized, "Server not initialized");
        return;
    }

    if (Method == "tools/list") {
        const auto Tools = Registry.List();
        std::size_t Begin = 0;
        std::size_t End = 0;
        std::optional<std::string> Next;
        if (!Paginate(Id, Params, Tools.size(), Begin, End, Next)) {
            return;
        }
        Json List = Json::array();
        for (std::size_t I = Begin; I < End; ++I) {
            const auto& T = Tools[I];
            List.push_back({{"name", T.Name}, {"title", T.Title}, {"description", T.Description}, {"inputSchema", T.InputSchema},
                            {"outputSchema", T.OutputSchema}, {"annotations", AnnotationsJson(T.Annotations, T.Title)}});
        }
        Json Result = {{"tools", std::move(List)}};
        if (Next) {
            Result["nextCursor"] = *Next;
        }
        Reply(Id, std::move(Result));
        return;
    }
    if (Method == "tools/call") {
        CallTool(Id, Params);
        return;
    }
    if (Method == "prompts/list") {
        std::size_t Begin = 0;
        std::size_t End = 0;
        std::optional<std::string> Next;
        if (!Paginate(Id, Params, Prompts.size(), Begin, End, Next)) {
            return;
        }
        Json List = Json::array();
        for (std::size_t I = Begin; I < End; ++I) {
            const McpPrompt& P = Prompts[I];
            Json Args = Json::array();
            for (const McpPromptArgument& A : P.Arguments) {
                Args.push_back({{"name", A.Name}, {"description", A.Description}, {"required", A.bRequired}});
            }
            List.push_back({{"name", P.Name}, {"title", P.Title}, {"description", P.Description}, {"arguments", std::move(Args)}});
        }
        Json Result = {{"prompts", std::move(List)}};
        if (Next) {
            Result["nextCursor"] = *Next;
        }
        Reply(Id, std::move(Result));
        return;
    }
    if (Method == "prompts/get") {
        if (!Params.contains("name") || !Params["name"].is_string()) {
            ReplyError(Id, McpErrors::InvalidParams, "name is required");
            return;
        }
        const std::string Name = Params["name"].get<std::string>();
        const auto It = std::ranges::find_if(Prompts, [&](const McpPrompt& P) { return P.Name == Name; });
        if (It == Prompts.end()) {
            ReplyError(Id, McpErrors::InvalidParams, "Unknown prompt");
            return;
        }
        std::map<std::string, std::string> Args;
        if (Params.contains("arguments")) {
            if (!Params["arguments"].is_object()) {
                ReplyError(Id, McpErrors::InvalidParams, "arguments must be an object");
                return;
            }
            for (const auto& [Key, Value] : Params["arguments"].items()) {
                if (!Value.is_string()) {
                    ReplyError(Id, McpErrors::InvalidParams, "prompt arguments are strings");
                    return;
                }
                Args[Key] = Value.get<std::string>();
            }
        }
        for (const McpPromptArgument& A : It->Arguments) {
            if (A.bRequired && !Args.contains(A.Name)) {
                ReplyError(Id, McpErrors::InvalidParams, "Missing required argument: " + A.Name);
                return;
            }
        }
        Result<std::string> Text = It->Render(Args);
        if (!Text) {
            ReplyError(Id, McpErrors::InvalidParams, Text.error().Message);
            return;
        }
        Reply(Id, {{"description", It->Description}, {"messages", Json::array({{{"role", "user"}, {"content", {{"type", "text"}, {"text", *Text}}}}})}});
        return;
    }
    if (Method == "resources/list") {
        std::size_t Begin = 0;
        std::size_t End = 0;
        std::optional<std::string> Next;
        if (!Paginate(Id, Params, Resources.Resources.size(), Begin, End, Next)) {
            return;
        }
        Json List = Json::array();
        for (std::size_t I = Begin; I < End; ++I) {
            const McpResource& R = Resources.Resources[I];
            List.push_back({{"uri", R.Uri}, {"name", R.Name}, {"title", R.Title}, {"description", R.Description}, {"mimeType", R.MimeType}});
        }
        Json Result = {{"resources", std::move(List)}};
        if (Next) {
            Result["nextCursor"] = *Next;
        }
        Reply(Id, std::move(Result));
        return;
    }
    if (Method == "resources/templates/list") {
        std::size_t Begin = 0;
        std::size_t End = 0;
        std::optional<std::string> Next;
        if (!Paginate(Id, Params, Resources.Templates.size(), Begin, End, Next)) {
            return;
        }
        Json List = Json::array();
        for (std::size_t I = Begin; I < End; ++I) {
            const McpResourceTemplate& R = Resources.Templates[I];
            List.push_back({{"uriTemplate", R.UriTemplate}, {"name", R.Name}, {"title", R.Title}, {"description", R.Description}, {"mimeType", R.MimeType}});
        }
        Json Result = {{"resourceTemplates", std::move(List)}};
        if (Next) {
            Result["nextCursor"] = *Next;
        }
        Reply(Id, std::move(Result));
        return;
    }
    if (Method == "resources/read") {
        if (!Params.contains("uri") || !Params["uri"].is_string() || Params["uri"].get_ref<const std::string&>().size() > 256 || !Resources.Read) {
            ReplyError(Id, McpErrors::InvalidParams, "uri is required");
            return;
        }
        const std::string Uri = Params["uri"].get<std::string>();
        RunAsync(Id, [this, Uri](std::stop_token Cancel, const Json& RequestId) {
            Result<std::string> Text = Resources.Read(Uri, GetCaller(), Cancel);
            if (Cancel.stop_requested()) {
                return;
            }
            if (!Text) {
                if (Text.error().Code == ErrorCode::NotFound || Text.error().Code == ErrorCode::InvalidArgument) {
                    ReplyError(RequestId, McpErrors::ResourceNotFound, "Resource not found");
                } else {
                    ReplyError(RequestId, McpErrors::InternalError, "Couldn't read the resource");
                }
                return;
            }
            Reply(RequestId, {{"contents", Json::array({{{"uri", Uri}, {"mimeType", "application/json"}, {"text", *Text}}})}});
        });
        return;
    }
    // server/discover (2026-07-28), sampling/roots/elicitation/logging/completion/tasks: not served.
    ReplyError(Id, McpErrors::MethodNotFound, "Method not found");
}

bool McpSession::Paginate(const Json& Id, const Json& Params, const std::size_t Total, std::size_t& OutBegin, std::size_t& OutEnd,
                          std::optional<std::string>& OutNextCursor) {
    OutBegin = 0;
    if (Params.contains("cursor")) {
        const std::optional<std::size_t> Offset = Params["cursor"].is_string() ? ParseCursor(Params["cursor"].get<std::string>()) : std::nullopt;
        if (!Offset || *Offset >= Total) {
            ReplyError(Id, McpErrors::InvalidParams, "Invalid cursor");
            return false;
        }
        OutBegin = *Offset;
    }
    const std::size_t Page = std::max<std::size_t>(1, Config.Limits.PageSize);
    OutEnd = std::min(Total, OutBegin + Page);
    if (OutEnd < Total) {
        OutNextCursor = MakeCursor(OutEnd);
    }
    return true;
}

void McpSession::RunAsync(const Json& Id, std::function<void(std::stop_token, const Json&)> Work) {
    const std::string Key = Dump(Id);
    std::stop_source Source;
    {
        std::scoped_lock Lock(Mutex);
        if (InFlight.contains(Key)) {
            ReplyError(Id, McpErrors::InvalidRequest, "Duplicate request id");
            return;
        }
        if (static_cast<int>(InFlight.size()) >= Config.Limits.MaxInFlight) {
            ReplyError(Id, McpErrors::LimitExceeded, "Too many requests in flight");
            return;
        }
        InFlight.emplace(Key, Source);
    }
    // Tool calls never run on the reader (or GUI) thread: always the TaskPool.
    Pool.Submit([this, Key, Id, Source, Work = std::move(Work)](std::stop_token PoolToken) mutable {
        std::stop_callback OnPoolStop(PoolToken, [&Source] { Source.request_stop(); });
        Work(Source.get_token(), Id);
        {
            std::scoped_lock Lock(Mutex);
            InFlight.erase(Key);
        }
        Idle.notify_all();
    });
}

void McpSession::CallTool(const Json& Id, const Json& Params) {
    if (!Params.contains("name") || !Params["name"].is_string()) {
        ReplyError(Id, McpErrors::InvalidParams, "name is required");
        return;
    }
    const std::string Name = Params["name"].get<std::string>();
    if (!Registry.Find(Name)) {
        ReplyError(Id, McpErrors::InvalidParams, "Unknown tool");
        return;
    }
    Json Arguments = Json::object();
    if (Params.contains("arguments")) {
        if (!Params["arguments"].is_object()) {
            ReplyError(Id, McpErrors::InvalidParams, "arguments must be an object");
            return;
        }
        Arguments = Params["arguments"];
    }
    std::optional<Json> ProgressToken;
    if (Params.contains("_meta") && Params["_meta"].is_object() && Params["_meta"].contains("progressToken")) {
        const Json& Token = Params["_meta"]["progressToken"];
        if (Token.is_string() || Token.is_number_integer()) {
            ProgressToken = Token;
        }
    }
    YTM_LOG(LogMcp, Info, "tools/call {}", Name);
    RunAsync(Id, [this, Name, Arguments = std::move(Arguments), ProgressToken](std::stop_token Cancel, const Json& RequestId) {
        ToolCallContext Context;
        Context.Caller = GetCaller();
        Context.Cancel = Cancel;
        // One "turn" per minute for external clients (they have no turns we can see).
        Context.TurnId = std::to_string(std::chrono::duration_cast<std::chrono::minutes>(std::chrono::steady_clock::now().time_since_epoch()).count());
        if (ProgressToken) {
            auto Last = std::make_shared<double>(-1.0);
            Context.Progress = [this, Token = *ProgressToken, Last](double Progress, double Total, const std::string& Message) {
                if (Progress <= *Last) {
                    return; // progress MUST increase
                }
                *Last = Progress;
                Json P = {{"progressToken", Token}, {"progress", Progress}};
                if (Total > 0) {
                    P["total"] = Total;
                }
                if (!Message.empty()) {
                    P["message"] = Message;
                }
                Notify("notifications/progress", std::move(P));
            };
        }
        Result<ToolResult> Outcome = Registry.Call(Name, Arguments, Context);
        if (Cancel.stop_requested()) {
            return; // the client cancelled: no response (MCP cancellation)
        }
        if (!Outcome) {
            if (Outcome.error().Code == ErrorCode::NotFound) {
                ReplyError(RequestId, McpErrors::InvalidParams, "Unknown tool");
                return;
            }
            // Handler failures are ours to word; their messages are app-written.
            Reply(RequestId, {{"content", Json::array({{{"type", "text"}, {"text", "The tool failed: " + Outcome.error().Message}}})}, {"isError", true}});
            return;
        }
        if (Outcome->bIsError) {
            Reply(RequestId, {{"content", Json::array({{{"type", "text"}, {"text", Outcome->ErrorText}}})}, {"isError", true}});
            return;
        }
        Reply(RequestId, {{"content", Json::array({{{"type", "text"}, {"text", Dump(Outcome->Structured)}}})},
                          {"structuredContent", Outcome->Structured},
                          {"isError", false}});
    });
}

} // namespace unsignedhx
