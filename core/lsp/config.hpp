#pragma once

// Language-server discovery and configuration.
//
// A large built-in registry covers the common servers. A JSON config file can
// override any field, add servers, or point at an already-running endpoint
// (Unix socket / TCP). The project file wins over the user file; `--config`
// replaces both.

#include <cstddef>
#include <filesystem>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dana::lsp {

    using nlohmann::json;

    struct [[nodiscard]] server_config {
        std::string              key;
        std::vector<std::string> command;
        std::vector<std::string> extensions; // lowercase, no leading dot; a filename matches too
        std::vector<std::string> root_markers;
        std::string              language_id;
        json                     initialization_options = json::object();
        json                     settings               = json::object();
        std::string              transport              = "stdio"; // stdio | unix | tcp
        std::string              socket_path;
        std::string              host;
        int                      port        = 0;
        bool                     initialized = false; // endpoint is already initialized
        bool                     shared      = true;  // allow the broker
        std::vector<std::string> env;
    };

    struct [[nodiscard]] config {
        std::map<std::string, server_config> servers;
        std::size_t                          idle_seconds = 900;
    };

    // Built-ins, then the user config, then the project config. An explicit path
    // (or $PROMPT_LSP_CONFIG) replaces the user/project files. A missing explicit
    // file is an error; a missing auto-discovered file is simply skipped.
    [[nodiscard]] config load_config(
      std::filesystem::path const&                root,
      std::optional<std::filesystem::path> const& explicit_path,
      std::string&                                error);

    // The server for `path`, or for `lang_override` (a registry key or an
    // extension). nullptr when nothing matches.
    [[nodiscard]] server_config const*
    find_server(config const& cfg, std::string_view path, std::string_view lang_override);

    // Walk up from `start` looking for one of the server's root markers; fall back
    // to the git root, then the working directory.
    [[nodiscard]] std::filesystem::path
    find_root(server_config const& server, std::filesystem::path const& start, std::filesystem::path const& git_root);

    [[nodiscard]] std::string language_id_for(server_config const& server, std::string_view path);

    // `--server "clangd --background-index"` -> a one-off stdio server entry.
    [[nodiscard]] server_config make_command_override(std::string_view command_text);

    // A stable key for the broker socket: the command, transport, options and
    // settings, not the whole config.
    [[nodiscard]] std::string config_fingerprint(server_config const& server);

    // The registry, exposed for `lsp.servers` and tests.
    [[nodiscard]] std::vector<server_config> builtin_servers();

    // Round-trip a server entry through JSON, for the broker launch arguments.
    [[nodiscard]] json          server_to_json(server_config const& server);
    [[nodiscard]] server_config server_from_json(json const& value, std::string& error);

} // namespace dana::lsp
