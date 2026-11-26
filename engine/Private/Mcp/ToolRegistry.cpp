#include "engine/Public/Mcp/ToolRegistry.h"

#include <algorithm>

#include "engine/Public/Core/LogCategories.h"
#include "engine/Public/Core/SchemaValidator.h"

namespace unsignedhx {

struct ToolRegistry::Entry {
    ToolDefinition Definition;
    SchemaValidator Input;
    SchemaValidator Output;
};

ToolRegistry::ToolRegistry() = default;
ToolRegistry::~ToolRegistry() = default;

namespace {
    bool IsValidToolName(const std::string& Name) {
        return !Name.empty() && Name.size() <= 64 && std::ranges::all_of(Name, [](const char C) { return (C >= 'a' && C <= 'z') || C == '_'; });
    }
} // namespace

Result<void> ToolRegistry::Register(ToolDefinition Definition) {
    if (!IsValidToolName(Definition.Name) || !Definition.Handler) {
        return MakeError(ErrorCode::InvalidArgument, "bad tool name or missing handler");
    }
    if (!Definition.InputSchema.is_object() || Definition.InputSchema.value("type", "") != "object" || !Definition.OutputSchema.is_object()) {
        return MakeError(ErrorCode::SchemaViolation, "tool schemas must be objects of type object");
    }
    Result<SchemaValidator> Input = SchemaValidator::Create(Definition.InputSchema);
    if (!Input) {
        return std::unexpected(Input.error());
    }
    Result<SchemaValidator> Output = SchemaValidator::Create(Definition.OutputSchema);
    if (!Output) {
        return std::unexpected(Output.error());
    }
    std::scoped_lock Lock(Mutex);
    if (Tools.contains(Definition.Name)) {
        return MakeError(ErrorCode::InvalidArgument, "duplicate tool " + Definition.Name);
    }
    const std::string Name = Definition.Name;
    Tools.emplace(Name, std::make_shared<const Entry>(Entry{std::move(Definition), std::move(*Input), std::move(*Output)}));
    return {};
}

std::vector<ToolRegistry::PublishedTool> ToolRegistry::List() const {
    std::scoped_lock Lock(Mutex);
    std::vector<PublishedTool> Out;
    Out.reserve(Tools.size());
    for (const auto& [Name, E] : Tools) { // std::map: sorted by name
        const ToolDefinition& D = E->Definition;
        Out.push_back(PublishedTool{D.Name, D.Title, D.Description, D.InputSchema, D.OutputSchema, D.Annotations, D.Kind});
    }
    return Out;
}

std::optional<ToolRegistry::PublishedTool> ToolRegistry::Find(const std::string& Name) const {
    std::scoped_lock Lock(Mutex);
    const auto It = Tools.find(Name);
    if (It == Tools.end()) {
        return std::nullopt;
    }
    const ToolDefinition& D = It->second->Definition;
    return PublishedTool{D.Name, D.Title, D.Description, D.InputSchema, D.OutputSchema, D.Annotations, D.Kind};
}

Result<ToolResult> ToolRegistry::Call(const std::string& Name, const nlohmann::json& Arguments, const ToolCallContext& Context) const {
    std::shared_ptr<const Entry> Tool;
    {
        std::scoped_lock Lock(Mutex);
        const auto It = Tools.find(Name);
        if (It == Tools.end()) {
            return MakeError(ErrorCode::NotFound, "unknown tool");
        }
        Tool = It->second;
    }
    if (Context.Cancel.stop_requested()) {
        return MakeError(ErrorCode::Cancelled, "cancelled");
    }
    const nlohmann::json Args = Arguments.is_null() ? nlohmann::json::object() : Arguments;
    if (Result<void> Valid = Tool->Input.Validate(Args); !Valid) {
        // The validator's message names JSON paths and rules from our own schema, never echoes values.
        return ToolResult::Failure("Invalid arguments: " + Valid.error().Message);
    }
    Result<ToolResult> Outcome = Tool->Definition.Handler(Args, Context);
    if (!Outcome) {
        return Outcome;
    }
    if (Outcome->bIsError) {
        Outcome->Structured = nlohmann::json::object();
        return Outcome;
    }
    if (Result<void> Valid = Tool->Output.Validate(Outcome->Structured); !Valid) {
        YTM_LOG(LogMcp, Error, "Tool {} produced output that fails its outputSchema", Name);
        return ToolResult::Failure("The tool produced an invalid result (an app bug); nothing was returned.");
    }
    if (Outcome->Structured.dump(-1, ' ', true, nlohmann::json::error_handler_t::replace).size() > MaxResultBytes) {
        YTM_LOG(LogMcp, Warning, "Tool {} result exceeded {} bytes", Name, MaxResultBytes);
        return ToolResult::Failure("The result was too large; ask for fewer items.");
    }
    return Outcome;
}

} // namespace unsignedhx
