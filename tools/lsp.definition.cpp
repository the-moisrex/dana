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

        node_task execute_lsp_definition() {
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
                throw usage_error("lsp.definition: expected FILE:LINE:COL or --symbol NAME\n");
            }

            auto const language = lsp::language_id_for(resolved.server, target.path.string());
            auto const result   = lsp_prompt::run(
              opt,
              resolved,
              "definition",
              json{
                {       "path", target.path.string()},
                {       "line",      target.pos.line},
                {  "character", target.pos.character},
                {"language_id",             language},
            });

            auto const locations = lsp::collect_locations(result);

            if (opt.json) {
                json out = json::array();
                for (auto const& loc : locations) {
                    out.push_back(lsp_prompt::location_to_json(loc));
                }
                co_yield out.dump(2);
                co_yield std::string_view("\n");
                co_return;
            }

            if (locations.empty()) {
                context.diagnostic_buffer() = "lsp.definition: no definition found\n";
                co_return;
            }
            for (auto const& loc : locations) {
                co_yield lsp_prompt::format_location(loc);
                co_yield std::string_view("\n");
            }
        }

        constexpr std::string_view help_lsp_definition = R"HELP(Usage: prompt lsp.definition FILE:LINE:COL [--json]
       prompt lsp.definition --symbol NAME [--json]

Asks the language server where the symbol at the position (or the named symbol)
is defined. If FILE is omitted, the first file the chain already mentioned (for
example by `.read`) is used; pass --line/--col for the position.

Options:
  --symbol NAME     Resolve the name through `workspace/symbol` first
  --line N          0-based line, when FILE has no :LINE:COL suffix
  --col N           0-based column
  --json            Emit JSON instead of `path:line:col`
  --server CMD      Use this language server command instead of the registry
  --lang ID         Pick the server by language id (or extension)
  --config PATH     Read the LSP configuration from PATH
  --timeout SEC     Request timeout in seconds (default 30)
  --no-broker       Run a one-shot server instead of the reusable broker
  --verbose         Show server log messages on stderr
  -h, --help        Show this help
)HELP";

    } // namespace

    std::string lsp_definition_title(tool_title_context const& ctx) {
        auto const symbol = title_flag_value(ctx.args, "--symbol");
        if (!symbol.empty()) {
            return "LSP definition " + std::string(symbol);
        }
        auto const operand =
          first_title_operand(ctx.args, {"--line", "--col", "--server", "--lang", "--config", "--timeout"});
        if (!operand.empty()) {
            return "LSP definition " + title_basename(operand);
        }
        return "LSP definition";
    }

    DANA_TOOL({
      .name           = "lsp.definition",
      .summary        = "Ask the language server where a symbol is defined.",
      .render_help_fn = help_lsp_definition | dana::as_help,
      .step_fn        = &execute_lsp_definition,
      .title_fn       = &lsp_definition_title,
      .category       = dana::tool_category::code,
      .required       = access::lsp,
    });

} // namespace dana
