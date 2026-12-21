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

        node_task execute_lsp_definition(basic_context& v) {
            auto opt = lsp_prompt::parse_common(v.args());

            std::string                   symbol;
            std::vector<std::string_view> rest;
            for (std::size_t i = 0; i < opt.rest.size(); ++i) {
                if (opt.rest[i] == "--symbol" && i + 1 < opt.rest.size()) {
                    symbol = std::string(opt.rest[++i]);
                } else {
                    rest.push_back(opt.rest[i]);
                }
            }

            auto target = lsp_prompt::parse_target(rest, lsp_prompt::chain_file(v));
            if (!target.path.empty()) {
                target.path = lsp_prompt::resolve_file(v, target.path);
            }
            auto const hint     = target.path;
            auto const resolved = lsp_prompt::resolve_server(v, opt, hint);
            if (!symbol.empty()) {
                target = lsp_prompt::resolve_symbol_target(v, opt, resolved, symbol);
            }
            if (target.path.empty() || !target.has_position) {
                throw usage_error("lsp.definition: expected FILE:LINE:COL or --symbol NAME\n");
            }

            auto const language = lsp::language_id_for(resolved.server, target.path.string());
            auto const result   = lsp_prompt::run(
              v,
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
                    out.push_back(lsp_prompt::location_to_json(v, loc));
                }
                {
                    std::string const dana_yield_chunk(out.dump(2));
                    co_yield std::string_view(dana_yield_chunk);
                }
                co_yield std::string_view("\n");
                co_return;
            }

            if (locations.empty()) {
                v.diagnostic_buffer() = "lsp.definition: no definition found\n";
                co_return;
            }
            for (auto const& loc : locations) {
                {
                    std::string const dana_yield_chunk(lsp_prompt::format_location(v, loc));
                    co_yield std::string_view(dana_yield_chunk);
                }
                co_yield std::string_view("\n");
            }
        }

        void render_help_lsp_definition(std::ostream& os) {
            os << R"EOF(Usage: prompt lsp.definition FILE:LINE:COL [--json]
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
)EOF";
        }

    } // namespace

    DANA_TOOL({
      .name           = "lsp.definition",
      .summary        = "Ask the language server where a symbol is defined.",
      .render_help_fn = &render_help_lsp_definition,
      .step_fn        = &execute_lsp_definition,
      .category       = dana::tool_category::code,
      .required       = access::lsp,
    });

} // namespace dana
