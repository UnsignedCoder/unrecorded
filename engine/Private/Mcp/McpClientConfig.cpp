#include "engine/Public/Mcp/McpClientConfig.h"

#include <nlohmann/json.hpp>

namespace unsignedhx::McpClientConfig {

namespace {
    std::string Utf8(const std::filesystem::path& Path) {
        const std::u8string Text = Path.u8string();
        return {reinterpret_cast<const char*>(Text.data()), Text.size()};
    }
} // namespace

std::string Snippet(const McpClientKind Kind, const std::filesystem::path& ShimPath) {
    const std::string Path = Utf8(ShimPath);
    switch (Kind) {
    case McpClientKind::ClaudeDesktop:
        return nlohmann::json({{"mcpServers", {{"unrecorded", {{"command", Path}, {"args", nlohmann::json::array()}}}}}}).dump(2);
    case McpClientKind::ClaudeCode: {
        // Windows paths can't contain '"', so double quotes are enough for cmd and PowerShell.
        return "claude mcp add --transport stdio --scope user unrecorded -- \"" + Path + "\"";
    }
    case McpClientKind::Generic:
        return nlohmann::json({{"name", "unrecorded"}, {"transport", "stdio"}, {"command", Path}, {"args", nlohmann::json::array()}}).dump(2);
    }
    return {};
}

std::string Instructions(const McpClientKind Kind) {
    switch (Kind) {
    case McpClientKind::ClaudeDesktop:
        return "Claude Desktop: Settings > Developer > Edit Config opens claude_desktop_config.json. Merge this into it, save, and restart Claude Desktop.";
    case McpClientKind::ClaudeCode:
        return "Claude Code: run this once in a terminal. --scope user makes it available in every project; leave it out to add it to the current project only.";
    case McpClientKind::Generic:
        return "Other MCP clients: add a stdio server with this command and no arguments. Unrecorded must be running with AI access on.";
    }
    return {};
}

} // namespace unsignedhx::McpClientConfig
