#include "lsp_common.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana {

    namespace {

        json diagnostic_to_json(basic_context const& v, std::filesystem::path const& path, json const& diagnostic) {
            json out{
              {"path", lsp_prompt::display_path(v, path)}
            };
            if (diagnostic.contains("range") && diagnostic.at("range").is_object()) {
                auto const& range = diagnostic.at("range");
                if (range.contains("start") && range.at("start").is_object()) {
                    auto const& start = range.at("start");
                    out["line"]       = start.value("line", 0) + 1;
                    out["column"]     = start.value("character", 0) + 1;
                }
            }
            auto const severity = diagnostic.value("severity", 0);
            out["severity"]     = lsp_prompt::severity_name(severity);
            out["severity_id"]  = severity;
            out["message"]      = diagnostic.value("message", std::string{});
            if (diagnostic.contains("source")) {
                out["source"] = diagnostic.at("source");
            }
            if (diagnostic.contains("code")) {
                out["code"] = diagnostic.at("code");
            }
            return out;
        }

        node_task execute_lsp_diagnostics(basic_context& v) {
            auto opt = lsp_prompt::parse_common(v.args());

            std::vector<std::filesystem::path> explicit_files;
            for (std::size_t i = 0; i < opt.rest.size(); ++i) {
                auto const arg = opt.rest[i];
                if (arg == "--file" && i + 1 < opt.rest.size()) {
                    explicit_files.emplace_back(std::string(opt.rest[++i]));
                } else if (arg.starts_with("--file=")) {
                    explicit_files.emplace_back(std::string(arg.substr(7)));
                } else if (!arg.starts_with("--")) {
                    explicit_files.emplace_back(std::string(arg));
                }
            }

            auto const files = lsp_prompt::target_files(v, explicit_files);
            if (files.empty()) {
                throw usage_error("lsp.diagnostics: expected at least one FILE (or a preceding `.read`)\n");
            }

            auto const resolved   = lsp_prompt::resolve_server(v, opt, files.front());
            auto const timeout_ms = static_cast<std::int64_t>(opt.timeout.count());

            std::vector<std::pair<std::string, json>> steps;
            steps.reserve(files.size());
            for (auto const& file : files) {
                auto const language = lsp::language_id_for(resolved.server, file.string());
                steps.emplace_back(
                  "diagnostics",
                  json{
                    {       "path", file.string()},
                    {"language_id",      language},
                    { "timeout_ms",    timeout_ms},
                });
            }

            auto const results = lsp_prompt::run_sequence(v, opt, resolved, steps);

            json all = json::array();
            for (std::size_t i = 0; i < results.size() && i < files.size(); ++i) {
                if (!results[i].is_array()) {
                    continue;
                }
                for (auto const& diagnostic : results[i]) {
                    all.push_back(diagnostic_to_json(v, files[i], diagnostic));
                }
            }

            if (opt.json) {
                {
                    std::string const dana_yield_chunk(all.dump(2));
                    co_yield std::string_view(dana_yield_chunk);
                }
                co_yield std::string_view("\n");
                co_return;
            }

            for (auto const& diagnostic : all) {
                {
                    std::string const dana_yield_chunk(std::format(
                      "{}:{}:{}: {} {}",
                      diagnostic.value("path", std::string{}),
                      diagnostic.value("line", 0),
                      diagnostic.value("column", 0),
                      diagnostic.value("severity", std::string{"diagnostic"}),
                      diagnostic.value("message", std::string{})));
                    co_yield std::string_view(dana_yield_chunk);
                }
                if (diagnostic.contains("source") && diagnostic.at("source").is_string()) {
                    {
                        std::string const dana_yield_chunk(" [" + diagnostic.at("source").get<std::string>() + "]");
                        co_yield std::string_view(dana_yield_chunk);
                    }
                }
                co_yield std::string_view("\n");
            }
        }

        void render_help_lsp_diagnostics(std::ostream& os) {
            os << R"EOF(Usage: prompt lsp.diagnostics FILE... [--json] [--timeout SEC]

Opens the files in the language server and prints the diagnostics it publishes
(errors, warnings, hints). With no FILE, the files the chain already mentioned
(for example by `.read`) are used. If the server does not push diagnostics
within the timeout, the pull model is tried when the server advertises it.

Options:
  --json            Emit JSON instead of `path:line:col: severity message`
  --timeout SEC     How long to wait for diagnostics (default 30)
  --server CMD      Use this language server command instead of the registry
  --lang ID         Pick the server by language id (or extension)
  --config PATH     Read the LSP configuration from PATH
  --no-broker       Run a one-shot server instead of the reusable broker
  --verbose         Show server log messages on stderr
  -h, --help        Show this help
)EOF";
        }

    } // namespace

    DANA_TOOL({
      .name           = "lsp.diagnostics",
      .summary        = "Print the diagnostics the language server reports for the given files.",
      .render_help_fn = &render_help_lsp_diagnostics,
      .step_fn        = &execute_lsp_diagnostics,
      .category       = dana::tool_category::code,
      .required       = access::lsp,
    });

} // namespace dana
