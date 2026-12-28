#include "lsp_common.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana {

    namespace {

        node_task execute_lsp_symbols() {
            auto opt = lsp_prompt::parse_common(context.args());

            std::vector<std::filesystem::path> explicit_files;
            std::optional<std::size_t>         limit;
            std::string                        query;
            bool                               workspace = false;

            for (std::size_t i = 0; i < opt.rest.size(); ++i) {
                auto const arg = opt.rest[i];
                if (arg == "--file" && i + 1 < opt.rest.size()) {
                    explicit_files.emplace_back(std::string(opt.rest[++i]));
                } else if (arg.starts_with("--file=")) {
                    explicit_files.emplace_back(std::string(arg.substr(7)));
                } else if (arg == "--limit" && i + 1 < opt.rest.size()) {
                    try {
                        limit = std::stoul(std::string(opt.rest[++i]));
                    } catch (...) {
                        throw usage_error("lsp.symbols: invalid --limit value\n");
                    }
                } else if (arg == "--workspace") {
                    workspace = true;
                } else if (query.empty()) {
                    query = std::string(arg);
                }
            }

            auto const files    = lsp_prompt::target_files(explicit_files);
            auto const hint     = files.empty() ? std::filesystem::path{} : files.front();
            auto const resolved = lsp_prompt::resolve_server(opt, hint);

            std::vector<lsp::symbol_info> symbols;
            if (!workspace && !files.empty()) {
                for (auto const& file : files) {
                    auto const language = lsp::language_id_for(resolved.server, file.string());
                    auto const result   = lsp_prompt::run(
                      opt,
                      resolved,
                      "documentSymbols",
                      json{
                        {       "path", file.string()},
                        {"language_id",      language},
                    });
                    for (auto& symbol : lsp::collect_symbols(result, file)) {
                        if (query.empty() || symbol.name.contains(query)) {
                            symbols.push_back(std::move(symbol));
                        }
                    }
                }
            } else {
                auto const result = lsp_prompt::run(
                  opt,
                  resolved,
                  "symbols",
                  json{
                    {"query", query},
                });
                symbols = lsp::collect_symbols(result);
            }

            if (limit && symbols.size() > *limit) {
                symbols.resize(*limit);
            }

            if (opt.json) {
                json out = json::array();
                for (auto const& symbol : symbols) {
                    out.push_back(lsp_prompt::symbol_to_json(symbol));
                }
                co_yield out.dump(2);
                co_yield std::string_view("\n");
                co_return;
            }

            for (auto const& symbol : symbols) {
                co_yield lsp_prompt::format_symbol(symbol);
                co_yield std::string_view("\n");
            }
        }

        constexpr std::string_view help_lsp_symbols =
          R"HELP(Usage: prompt lsp.symbols [QUERY] [--file FILE...] [--limit N] [--json]
       some-command | prompt lsp.symbols [QUERY] [--file FILE...] [--limit N] [--json]

Searches the language server for symbols. With no --file, it lists the symbols
declared in the files the chain already mentioned (for example by `.read`); if
there are none, it asks the server for workspace symbols matching QUERY. With
--file, it lists the symbols declared in those files and filters them by QUERY.

Options:
  --file FILE       Restrict the search to a file (repeatable)
  --workspace       Force a workspace-wide search even when the chain has files
  --limit N         Print at most N symbols
  --json            Emit JSON instead of `path:line:col: kind name`
  --server CMD      Use this language server command instead of the registry
  --lang ID         Pick the server by language id (or extension)
  --config PATH     Read the LSP configuration from PATH
  --timeout SEC     Request timeout in seconds (default 30)
  --no-broker       Run a one-shot server instead of the reusable broker
  --verbose         Show server log messages on stderr
  -h, --help        Show this help
)HELP";

    } // namespace

    std::string lsp_symbols_title(tool_title_context const& ctx) {
        auto const operand =
          first_title_operand(ctx.args, {"--file", "--limit", "--server", "--lang", "--config", "--timeout"});
        if (!operand.empty()) {
            return "LSP symbols " + std::string(operand);
        }
        return "LSP symbols";
    }

    DANA_TOOL({
      .name           = "lsp.symbols",
      .summary        = "Search the language server for symbols, either workspace-wide or inside the "
                        "given files.",
      .render_help_fn = help_lsp_symbols | dana::as_help,
      .step_fn        = &execute_lsp_symbols,
      .title_fn       = &lsp_symbols_title,
      .category       = dana::tool_category::code,
      .required       = access::lsp,
    });

} // namespace dana
