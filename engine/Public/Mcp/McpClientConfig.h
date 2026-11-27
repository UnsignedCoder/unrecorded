#pragma once
#include <cstdint>
#include <filesystem>
#include <string>

namespace unsignedhx {
    /** @brief The MCP clients the setup screen has instructions for (plan 13.9). */
    enum class McpClientKind : std::uint8_t {
        /** Claude Desktop: `claude_desktop_config.json`. */
        ClaudeDesktop,
        /** Claude Code: `claude mcp add`. */
        ClaudeCode,
        /** Any stdio MCP client: command + args. */
        Generic,
    };

    /**
     * @brief Copy-paste configuration for an MCP client, pointing at the shim by **absolute path**
     *        (AI_AND_MCP: the shim is never on PATH, so a bare name could resolve to something else).
     *
     * JSON snippets are produced with a JSON serialiser, so a path with quotes or backslashes is
     * escaped correctly; the shell command quotes the path.
     */
    namespace McpClientConfig {
        /**
         * @brief The snippet text.
         * @param Kind Which client.
         * @param ShimPath Absolute path of `unrecorded-mcp.exe`.
         */
        std::string Snippet(McpClientKind Kind, const std::filesystem::path& ShimPath);
        /** @brief Where it goes, in one app-written sentence. */
        std::string Instructions(McpClientKind Kind);
    } // namespace McpClientConfig
} // namespace unsignedhx
