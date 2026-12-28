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

        node_task execute_lsp_servers() {
            auto opt = lsp_prompt::parse_common(context.args());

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

            auto const config_root =
              context.env().git_root.empty() ? context.env().working_dir : context.env().git_root;
            std::string error;
            auto const  cfg = lsp::load_config(config_root, opt.config, error);
            if (!error.empty()) {
                throw soft_error(error + "\n");
            }

            if (stop_all || stop) {
                std::vector<std::string> stopped;

                if (!stop_all && opt.server) {
                    auto const override = lsp::make_command_override(*opt.server);
                    auto const root     = lsp::find_root(
                      override,
                      file_hint.empty() ? context.env().working_dir : std::filesystem::path(file_hint),
                      context.env().git_root);
                    if (lsp::stop_broker(root, override, error)) {
                        stopped.emplace_back("override");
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
                          file_hint.empty() ? context.env().working_dir : std::filesystem::path(file_hint),
                          context.env().git_root);
                        if (lsp::stop_broker(root, server, error)) {
                            stopped.push_back(key);
                        }
                    }
                }
                if (opt.json) {
                    co_yield json(stopped).dump(2);
                    co_yield std::string_view("\n");
                    co_return;
                }
                if (stopped.empty()) {
                    context.diagnostic_buffer() = "lsp.servers: no running broker matched\n";
                    co_return;
                }
                for (auto const& key : stopped) {
                    co_yield "stopped " + key + "\n";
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
                    auto const root  = lsp::find_root(server, context.env().working_dir, context.env().git_root);
                    entry["running"] = lsp::broker_running(root, server);
                    out.push_back(std::move(entry));
                }
                co_yield out.dump(2);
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
                co_yield std::format("{:<16} {}\n", key, command.empty() ? "<endpoint>" : command);
                if (!server.extensions.empty()) {
                    std::string extensions;
                    for (auto const& extension : server.extensions) {
                        if (!extensions.empty()) {
                            extensions += ' ';
                        }
                        extensions += extension;
                    }
                    co_yield std::format("{:<16} .{}\n", "", extensions);
                }
            }
        }

        constexpr std::string_view help_lsp_servers =
          R"HELP(Usage: prompt lsp.servers [--json] [--stop | --stop-all] [--file FILE] [--lang ID]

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
)HELP";

    } // namespace

    std::string lsp_servers_title(tool_title_context const&) {
        return "LSP servers";
    }

    DANA_TOOL({
      .name           = "lsp.servers",
      .summary        = "List the configured language servers and stop their reusable brokers.",
      .render_help_fn = help_lsp_servers | dana::as_help,
      .step_fn        = &execute_lsp_servers,
      .title_fn       = &lsp_servers_title,
      .category       = dana::tool_category::code,
      .required       = access::lsp,
    });

} // namespace dana
