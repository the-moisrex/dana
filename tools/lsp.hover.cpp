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
            auto const  hint     = target.path;
            auto const  root     = lsp_prompt::project_root();
            bool        fallback = opt.fallback == lsp_prompt::fallback_mode::force;
            std::string reason;

            json result = json::object();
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
                                throw usage_error("lsp.hover: expected FILE:LINE:COL or --symbol NAME\n");
                            }
                            auto const language = lsp::language_id_for(resolved.server, target.path.string());
                            result              = lsp_prompt::run(
                              opt,
                              resolved,
                              "hover",
                              json{
                                {       "path", target.path.string()},
                                {       "line",      target.pos.line},
                                {  "character", target.pos.character},
                                {"language_id",             language},
                            });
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
                lsp_prompt::report_fallback("lsp.hover", reason);
                std::optional<toolkit::code_symbol> hover;
                if (!symbol.empty()) {
                    hover = toolkit::hover_symbol(symbol, root);
                } else {
                    if (target.path.empty() || !target.has_position) {
                        throw usage_error("lsp.hover: expected FILE:LINE:COL or --symbol NAME\n");
                    }
                    auto const path    = lsp_prompt::absolute_path(target.path);
                    auto const content = lsp::read_text_file(path);
                    if (!content.empty()) {
                        auto const offset = lsp::offset_for_position(content, target.pos, "utf-8");
                        hover             = toolkit::hover_at(path, offset, root);
                    }
                }
                if (!hover.has_value()) {
                    if (opt.json) {
                        co_yield std::string_view("{}\n");
                        co_return;
                    }
                    context.diagnostic_buffer() += "lsp.hover: no hover information\n";
                    co_return;
                }
                auto const value = !hover->signature.empty() ? hover->signature : hover->name;
                if (opt.json) {
                    result = json{
                      {"contents", json{{"kind", "plaintext"}, {"value", value}}},
                      {  "source",                                 "tree-sitter"},
                    };
                    co_yield result.dump(2);
                    co_yield std::string_view("\n");
                    co_return;
                }
                std::string out = value;
                if (out.empty() || out.back() != '\n') {
                    out += '\n';
                }
                co_yield out;
                co_return;
            }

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
  --fallback MODE   auto (default), off, or force tree-sitter when no server is available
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
          first_title_operand(ctx.args,
                              {"--line", "--col", "--server", "--lang", "--config", "--timeout", "--fallback"});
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
