#include "lsp_common.hpp"

#include <cstddef>
#include <filesystem>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana {

    namespace {

        node_task execute_lsp_servers(basic_context& v) {
            auto opt = lsp_prompt::parse_common(v.args());

            bool        stop     = false;
            bool        stop_all = false;
            std::string file_hint;
            for (std::size_t i = 0; i < opt.rest.size(); ++i) {
                auto const arg = opt.rest[i];
                if (arg == "--stop") {
                    stop = true;
                } else if (arg == "--stop-all") {
                    stop_all = true;
                } else if (arg == "--file" && i + 1 < opt.rest.size()) {
                    file_hint = std::string(opt.rest[++i]);
                } else if (!arg.starts_with("--")) {
                    file_hint = std::string(arg);
                }
            }

            auto const  config_root = v.env().git_root.empty() ? v.env().working_dir : v.env().git_root;
            std::string error;
            auto        cfg = lsp::load_config(config_root, opt.config, error);
            if (!error.empty()) {
                throw soft_error(error + "\n");
            }

            if (stop_all || stop) {
                std::vector<std::string> stopped;

                if (!stop_all && opt.server) {
                    auto const override = lsp::make_command_override(*opt.server);
                    auto const root     = lsp::find_root(
                      override,
                      file_hint.empty() ? v.env().working_dir : std::filesystem::path(file_hint),
                      v.env().git_root);
                    if (lsp::stop_broker(root, override, error)) {
                        stopped.push_back("override");
                    }
                } else {
                    std::string target_key;
                    if (!stop_all) {
                        if (auto const* match = lsp::find_server(cfg, file_hint, opt.lang); match != nullptr) {
                            target_key = match->key;
                        }
                    }
                    for (auto const& [key, server] : cfg.servers) {
                        if (!stop_all && key != target_key) {
                            continue;
                        }
                        auto const root = lsp::find_root(
                          server,
                          file_hint.empty() ? v.env().working_dir : std::filesystem::path(file_hint),
                          v.env().git_root);
                        if (lsp::stop_broker(root, server, error)) {
                            stopped.push_back(key);
                        }
                    }
                }
                if (opt.json) {
                    {
                        std::string const dana_yield_chunk(json(stopped).dump(2));
                        co_yield std::string_view(dana_yield_chunk);
                    }
                    co_yield std::string_view("\n");
                    co_return;
                }
                if (stopped.empty()) {
                    v.diagnostic_buffer() = "lsp.servers: no running broker matched\n";
                    co_return;
                }
                for (auto const& key : stopped) {
                    {
                        std::string const dana_yield_chunk("stopped " + key + "\n");
                        co_yield std::string_view(dana_yield_chunk);
                    }
                }
                co_return;
            }

            if (opt.json) {
                json out = json::array();
                for (auto const& [key, server] : cfg.servers) {
                    json entry{
                      {        "key",                key},
                      {    "command",     server.command},
                      { "extensions",  server.extensions},
                      {"language_id", server.language_id},
                      {  "transport",   server.transport},
                      {     "shared",      server.shared},
                    };
                    auto const root  = lsp::find_root(server, v.env().working_dir, v.env().git_root);
                    entry["running"] = lsp::broker_running(root, server);
                    out.push_back(std::move(entry));
                }
                {
                    std::string const dana_yield_chunk(out.dump(2));
                    co_yield std::string_view(dana_yield_chunk);
                }
                co_yield std::string_view("\n");
                co_return;
            }

            for (auto const& [key, server] : cfg.servers) {
                std::string command;
                for (auto const& part : server.command) {
                    if (!command.empty()) {
                        command += ' ';
                    }
                    command += part;
                }
                {
                    std::string const dana_yield_chunk(
                      std::format("{:<16} {}\n", key, command.empty() ? "<endpoint>" : command));
                    co_yield std::string_view(dana_yield_chunk);
                }
                if (!server.extensions.empty()) {
                    std::string extensions;
                    for (auto const& extension : server.extensions) {
                        if (!extensions.empty()) {
                            extensions += ' ';
                        }
                        extensions += extension;
                    }
                    {
                        std::string const dana_yield_chunk(std::format("{:<16} .{}\n", "", extensions));
                        co_yield std::string_view(dana_yield_chunk);
                    }
                }
            }
        }

        void render_help_lsp_servers(std::ostream& os) {
            os << R"EOF(Usage: prompt lsp.servers [--json] [--stop | --stop-all] [--file FILE] [--lang ID]

Lists the language servers in the registry and the configuration files that
override them. `--stop` stops the reusable broker for one server; `--stop-all`
stops every broker for the current root.

Options:
  --stop            Stop the broker for the server matching --lang/--file
  --stop-all        Stop every running broker for the current root
  --file FILE       Pick the server by a file's extension
  --lang ID         Pick the server by language id (or extension)
  --config PATH     Read the LSP configuration from PATH
  --json            Emit JSON
  -h, --help        Show this help
)EOF";
        }

    } // namespace

    DANA_TOOL({
      .name           = "lsp.servers",
      .summary        = "List the configured language servers and stop their reusable brokers.",
      .render_help_fn = &render_help_lsp_servers,
      .step_fn        = &execute_lsp_servers,
      .category       = dana::tool_category::code,
      .required       = access::lsp,
    });

} // namespace dana
