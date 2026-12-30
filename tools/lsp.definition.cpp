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
            auto const  hint          = target.path;
            auto const  root          = lsp_prompt::project_root();
            bool        fallback      = opt.fallback == lsp_prompt::fallback_mode::force;
            bool        used_fallback = false;
            std::string reason;

            std::vector<lsp::location> locations;
            if (!fallback) {
                auto const resolution = lsp_prompt::try_resolve_server(opt, hint);
                if (!resolution.server.has_value()) {
                    if (opt.fallback == lsp_prompt::fallback_mode::off) {
                        throw soft_error(resolution.reason + "\n");
                    }
                    fallback = true;
                    reason   = resolution.reason;
                } else {
                    auto const& resolved = *resolution.server;
                    try {
                        if (!symbol.empty()) {
                            auto const found = lsp_prompt::try_resolve_symbol_target(opt, resolved, symbol, hint);
                            if (!found.has_value()) {
                                if (opt.fallback == lsp_prompt::fallback_mode::off) {
                                    throw soft_error(std::format("lsp: symbol not found: {}\n", symbol));
                                }
                                fallback = true;
                                reason   = std::format("symbol not found: {}", symbol);
                            } else {
                                target = *found;
                            }
                        }
                        if (!fallback) {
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
                            locations = lsp::collect_locations(result);
                        }
                    } catch (lsp_prompt::server_unavailable_error const& error) {
                        if (opt.fallback == lsp_prompt::fallback_mode::off) {
                            throw;
                        }
                        fallback = true;
                        reason   = error.what();
                    }
                }
            }

            if (fallback) {
                used_fallback = true;
                lsp_prompt::report_fallback("lsp.definition", reason);
                std::vector<toolkit::code_location> found;
                if (!symbol.empty()) {
                    found = toolkit::definitions(symbol, root);
                } else {
                    if (target.path.empty() || !target.has_position) {
                        throw usage_error("lsp.definition: expected FILE:LINE:COL or --symbol NAME\n");
                    }
                    auto const identifier =
                      lsp_prompt::identifier_at_position(lsp_prompt::absolute_path(target.path), target.pos);
                    if (!identifier.empty()) {
                        found = toolkit::definitions(identifier, root);
                    }
                }
                locations.reserve(found.size());
                for (auto const& location : found) {
                    locations.push_back(lsp_prompt::to_lsp_location(location));
                }
            }

            if (opt.json) {
                json out = json::array();
                for (auto const& loc : locations) {
                    auto entry = lsp_prompt::location_to_json(loc);
                    if (used_fallback) {
                        entry["source"] = "tree-sitter";
                    }
                    out.push_back(std::move(entry));
                }
                co_yield out.dump(2);
                co_yield std::string_view("\n");
                co_return;
            }

            if (locations.empty()) {
                if (used_fallback) {
                    context.diagnostic_buffer() += "lsp.definition: no definition found\n";
                } else {
                    context.diagnostic_buffer() = "lsp.definition: no definition found\n";
                }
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
  --fallback MODE   auto (default), off, or force tree-sitter when no server is available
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
          first_title_operand(ctx.args,
                              {"--line", "--col", "--server", "--lang", "--config", "--timeout", "--fallback"});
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
