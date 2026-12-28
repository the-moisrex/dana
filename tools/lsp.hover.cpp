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

        node_task execute_lsp_hover() {
            auto opt = lsp_prompt::parse_common(context.args());

            std::string                   symbol;
            std::vector<std::string_view> rest;
            for (std::size_t i = 0; i < opt.rest.size(); ++i) {
                if (opt.rest[i] == "--symbol" && i + 1 < opt.rest.size()) {
                    symbol = std::string(opt.rest[++i]);
                } else {
                    rest.push_back(opt.rest[i]);
                }
            }

            auto target = lsp_prompt::parse_target(rest, lsp_prompt::chain_file());
            if (!target.path.empty()) {
                target.path = lsp_prompt::resolve_file(target.path);
            }
            auto const hint     = target.path;
            auto const resolved = lsp_prompt::resolve_server(opt, hint);
            if (!symbol.empty()) {
                target = lsp_prompt::resolve_symbol_target(opt, resolved, symbol);
            }
            if (target.path.empty() || !target.has_position) {
                throw usage_error("lsp.hover: expected FILE:LINE:COL or --symbol NAME\n");
            }

            auto const language = lsp::language_id_for(resolved.server, target.path.string());
            auto const result   = lsp_prompt::run(
              opt,
              resolved,
              "hover",
              json{
                {       "path", target.path.string()},
                {       "line",      target.pos.line},
                {  "character", target.pos.character},
                {"language_id",             language},
            });

            if (opt.json) {
                std::string out  = result.dump(2);
                out             += '\n';
                co_yield out;
                co_return;
            }

            auto const text = lsp_prompt::hover_text(result);
            if (text.empty()) {
                context.diagnostic_buffer() = "lsp.hover: no hover information\n";
                co_return;
            }
            std::string out = text;
            if (out.empty() || out.back() != '\n') {
                out += '\n';
            }
            co_yield out;
        }

        constexpr std::string_view help_lsp_hover = R"HELP(Usage: prompt lsp.hover FILE:LINE:COL [--json]
       prompt lsp.hover --symbol NAME [--json]

Asks the language server for the hover text (type, documentation) of the symbol
at the position (or the named symbol). If FILE is omitted, the first file the
chain already mentioned (for example by `.read`) is used; pass --line/--col for
the position.

Options:
  --symbol NAME     Resolve the name through `workspace/symbol` first
  --line N          0-based line, when FILE has no :LINE:COL suffix
  --col N           0-based column
  --json            Emit the raw LSP Hover object
  --server CMD      Use this language server command instead of the registry
  --lang ID         Pick the server by language id (or extension)
  --config PATH     Read the LSP configuration from PATH
  --timeout SEC     Request timeout in seconds (default 30)
  --no-broker       Run a one-shot server instead of the reusable broker
  --verbose         Show server log messages on stderr
  -h, --help        Show this help
)HELP";

    } // namespace

    std::string lsp_hover_title(tool_title_context const& ctx) {
        auto const symbol = title_flag_value(ctx.args, "--symbol");
        if (!symbol.empty()) {
            return "LSP hover " + std::string(symbol);
        }
        auto const operand =
          first_title_operand(ctx.args, {"--line", "--col", "--server", "--lang", "--config", "--timeout"});
        if (!operand.empty()) {
            return "LSP hover " + title_basename(operand);
        }
        return "LSP hover";
    }

    DANA_TOOL({
      .name           = "lsp.hover",
      .summary        = "Ask the language server for the hover text of a symbol.",
      .render_help_fn = help_lsp_hover | dana::as_help,
      .step_fn        = &execute_lsp_hover,
      .title_fn       = &lsp_hover_title,
      .category       = dana::tool_category::code,
      .required       = access::lsp,
    });

} // namespace dana
