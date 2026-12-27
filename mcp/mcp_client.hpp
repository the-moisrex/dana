#pragma once

// The MCP client: connect to remote MCP servers, discover their tools, and bring
// them into the authoritative registry/catalog as dynamic descriptors.
//
// A discovered tool is registered as `<server>__<tool>` so it can never shadow a
// native prompt. Its calls still go through `execute_tool` (policy,
// truncation, output validation); `execute_remote` is the descriptor hook that
// forwards the raw JSON to the connection that owns the tool.

#include "../runtime/catalog_context.hpp"
#include "../runtime/tool_result.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dana::tool_call {
    struct call;
} // namespace dana::tool_call

namespace dana::lsp {
    class transport;
} // namespace dana::lsp

namespace dana::mcp {

    struct [[nodiscard]] server_config {
        std::string              name;
        std::vector<std::string> command;
        std::vector<std::string> env; // "KEY=VALUE" entries
        std::filesystem::path    cwd;
    };

    struct [[nodiscard]] remote_tool {
        std::string    name; // the server's own name
        std::string    description;
        nlohmann::json input_schema = nlohmann::json::object();
    };

    // One live stdio connection to an MCP server.
    struct [[nodiscard]] mcp_client {
        static std::unique_ptr<mcp_client> connect(server_config const& config, std::string& error);

        ~mcp_client();
        mcp_client(mcp_client const&)            = delete;
        mcp_client& operator=(mcp_client const&) = delete;
        mcp_client(mcp_client&&)                 = delete;
        mcp_client& operator=(mcp_client&&)      = delete;

        [[nodiscard]] bool                     initialize(std::string& error);
        [[nodiscard]] std::vector<remote_tool> list_tools(std::string& error);
        [[nodiscard]] tool_result call_tool(std::string_view name, nlohmann::json const& arguments, std::string& error);

        [[nodiscard]] std::string const& server_name() const {
            return m_name;
        }

      private:
        mcp_client() = default;

        [[nodiscard]] std::optional<nlohmann::json>
        request(std::string_view method, nlohmann::json const& params, std::string& error);

        std::string                     m_name;
        std::unique_ptr<lsp::transport> m_transport;
        std::int64_t                    m_next_id = 1;
    };

    // Where the server list lives: `<git-root>/.prompt/mcp.json` then
    // `$XDG_CONFIG_HOME/prompt/mcp.json` (project entries win a name clash).
    [[nodiscard]] std::filesystem::path config_path(std::filesystem::path const& git_root);

    // Parse the config. `error` is set only for a malformed file; a missing file
    // is an empty list.
    [[nodiscard]] std::vector<server_config> load_servers(std::filesystem::path const& git_root, std::string& error);

    struct [[nodiscard]] connect_report {
        std::vector<std::string> servers;
        std::size_t              tools = 0;
    };

    // Connect to every configured server (or only `only`, when non-empty),
    // discover tools, and register them. Returns false with `error` on the first
    // server that cannot be reached or initialized; already-registered tools stay.
    [[nodiscard]] bool connect_servers(
      std::filesystem::path const&    git_root,
      std::vector<std::string> const& only,
      connect_report&                 report,
      std::string&                    error);

    // Drop every connection and the dynamic prompts they registered.
    void disconnect_all();

    // The descriptor hook for a discovered tool: forward `call.input` to the
    // owning connection. Never called for a native prompt.
    [[nodiscard]] tool_result execute_remote(tool_call::call const& call, catalog_context const& ctx);

} // namespace dana::mcp
