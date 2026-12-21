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

        void execute_lsp_request_impl(basic_context& v) {
            auto opt = lsp_prompt::parse_common(v.args());

            std::string                        method;
            std::optional<json>                params;
            std::vector<std::filesystem::path> explicit_files;

            for (std::size_t i = 0; i < opt.rest.size(); ++i) {
                auto const arg = opt.rest[i];
                if (arg == "--params" && i + 1 < opt.rest.size()) {
                    auto parsed = json::parse(std::string(opt.rest[++i]), nullptr, false);
                    if (parsed.is_discarded()) {
                        throw usage_error("lsp.request: --params is not valid JSON\n");
                    }
                    params = std::move(parsed);
                } else if (arg == "--file" && i + 1 < opt.rest.size()) {
                    explicit_files.emplace_back(std::string(opt.rest[++i]));
                } else if (arg.starts_with("--file=")) {
                    explicit_files.emplace_back(std::string(arg.substr(7)));
                } else if (method.empty()) {
                    method = std::string(arg);
                }
            }

            if (method.empty()) {
                throw usage_error("lsp.request: expected an LSP METHOD\n");
            }

            auto const files    = lsp_prompt::target_files(v, explicit_files);
            auto const hint     = files.empty() ? std::filesystem::path{} : files.front();
            auto const resolved = lsp_prompt::resolve_server(v, opt, hint);

            std::vector<std::pair<std::string, json>> steps;
            steps.reserve(files.size() + 1);
            for (auto const& file : files) {
                auto const language = lsp::language_id_for(resolved.server, file.string());
                steps.emplace_back("open",
                                   json{
                                     {       "path", file.string()},
                                     {"language_id",      language}
                });
            }
            steps.emplace_back(
              "request",
              json{
                {"method",                          method},
                {"params", params.value_or(json::object())},
            });

            auto const results = lsp_prompt::run_sequence(v, opt, resolved, steps);

            v.out()  = results.back().dump(2);
            v.out() += '\n';
        }

        static node_task execute_lsp_request(basic_context& ctx) {
            execute_lsp_request_impl(ctx);
            co_return;
        }

        void render_help_lsp_request(std::ostream& os) {
            os << R"EOF(Usage: prompt lsp.request METHOD [--params JSON] [--file FILE...] [--json]

Sends a raw LSP request to the language server and prints the JSON result. Use
it for methods without a dedicated prompt (signatureHelp, codeAction, ...).
With no --file, the files the chain already mentioned (for example by `.read`)
are opened before the request.

Options:
  --params JSON     The request parameters object
  --file FILE       Open the file before sending the request (repeatable)
  --json            Emit JSON (the default; accepted for symmetry)
  --server CMD      Use this language server command instead of the registry
  --lang ID         Pick the server by language id (or extension)
  --config PATH     Read the LSP configuration from PATH
  --timeout SEC     Request timeout in seconds (default 30)
  --no-broker       Run a one-shot server instead of the reusable broker
  --verbose         Show server log messages on stderr
  -h, --help        Show this help
)EOF";
        }

    } // namespace

    DANA_TOOL({
      .name           = "lsp.request",
      .summary        = "Send a raw LSP request to the language server and print the JSON result.",
      .render_help_fn = &render_help_lsp_request,
      .step_fn        = &execute_lsp_request,
      .category       = dana::tool_category::code,
      .required       = access::lsp,
    });

} // namespace dana
