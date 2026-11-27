#pragma once
#include "engine/Public/Assistant/AssistantSession.h"
#include "engine/Public/Mcp/ToolRegistry.h"

namespace unsignedhx {
    /**
     * @brief IAssistantTools over the shared ToolRegistry: the production tool path of the
     *        built-in assistant. External MCP clients call the same registry, and the write tools
     *        ask the same ConsentGate inside their handlers, so there is exactly one gate.
     *
     * Header-only on purpose: it is a pass-through with no logic of its own to drift from the
     * registry's.
     */
    class RegistryAssistantTools final : public IAssistantTools {
    public:
        /** @param InRegistry The app's one registry (outlives this adapter). */
        explicit RegistryAssistantTools(const ToolRegistry& InRegistry) : Registry(InRegistry) {}

        std::vector<ToolRegistry::PublishedTool> List() const override { return Registry.List(); }

        Result<ToolResult> Call(const std::string& Name, const nlohmann::json& Arguments, const ToolCallContext& Context) const override {
            return Registry.Call(Name, Arguments, Context);
        }

    private:
        /** The shared registry. */
        const ToolRegistry& Registry;
    };
} // namespace unsignedhx
