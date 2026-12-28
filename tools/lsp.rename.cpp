#include "lsp_common.hpp"

#include <cstddef>
#include <filesystem>
#include <ostream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace dana {

    namespace {

        node_task execute_lsp_rename() {
            auto opt = lsp_prompt::parse_common(context.args());

            bool                          dry_run = false;
            bool                          force   = false;
            std::string                   symbol;
            std::vector<std::string_view> positionals;
            lsp::position                 pos;
            bool                          has_position = false;

            for (std::size_t i = 0; i < opt.rest.size(); ++i) {
                auto const arg = opt.rest[i];
                if (arg == "--symbol" && i + 1 < opt.rest.size()) {
                    symbol = std::string(opt.rest[++i]);
                } else if (arg == "--dry-run") {
                    dry_run = true;
                } else if (arg == "--force") {
                    force = true;
                } else if (arg == "--line" && i + 1 < opt.rest.size()) {
                    try {
                        pos.line     = std::stoul(std::string(opt.rest[++i]));
                        has_position = true;
                    } catch (...) {
                        throw usage_error("lsp.rename: invalid --line value\n");
                    }
                } else if (arg == "--col" && i + 1 < opt.rest.size()) {
                    try {
                        pos.character = std::stoul(std::string(opt.rest[++i]));
                        has_position  = true;
                    } catch (...) {
                        throw usage_error("lsp.rename: invalid --col value\n");
                    }
                } else {
                    positionals.push_back(arg);
                }
            }

            std::filesystem::path path;
            std::string           new_name;
            auto const            fallback = lsp_prompt::chain_file();

            if (!symbol.empty()) {
                if (positionals.empty()) {
                    throw usage_error("lsp.rename: expected NEW_NAME\n");
                }
                new_name = std::string(positionals.back());
            } else if (positionals.size() >= 2) {
                std::filesystem::path parsed_path;
                lsp::position         parsed_pos;
                if (lsp_prompt::split_file_position(positionals.front(), parsed_path, parsed_pos)) {
                    path         = std::move(parsed_path);
                    pos          = parsed_pos;
                    has_position = true;
                } else {
                    path = std::filesystem::path(std::string(positionals.front()));
                }
                new_name = std::string(positionals.back());
            } else if (positionals.size() == 1 && has_position && !fallback.empty()) {
                // `.read file .lsp.rename --line N --col N NEW_NAME`
                path     = fallback;
                new_name = std::string(positionals.front());
            } else {
                throw usage_error("lsp.rename: expected FILE:LINE:COL NEW_NAME or --symbol NAME NEW_NAME\n");
            }

            if (!path.empty()) {
                path = lsp_prompt::resolve_file(path);
            }
            auto const hint     = path.empty() ? fallback : path;
            auto const resolved = lsp_prompt::resolve_server(opt, hint);
            if (!symbol.empty()) {
                auto const target = lsp_prompt::resolve_symbol_target(opt, resolved, symbol);
                path              = target.path;
                pos               = target.pos;
                has_position      = true;
            }
            if (path.empty() || !has_position || new_name.empty()) {
                throw usage_error("lsp.rename: expected FILE:LINE:COL NEW_NAME or --symbol NAME NEW_NAME\n");
            }

            auto const language = lsp::language_id_for(resolved.server, path.string());
            auto const encoding = lsp_prompt::query_encoding(opt, resolved);
            auto const edit     = lsp_prompt::run(
              opt,
              resolved,
              "rename",
              json{
                {       "path", path.string()},
                {       "line",      pos.line},
                {  "character", pos.character},
                {   "new_name",      new_name},
                {"language_id",      language},
            });

            if (!edit.is_object() || edit.empty()) {
                context.diagnostic_buffer() = "lsp.rename: the server returned no edits\n";
                co_return;
            }

            std::vector<lsp::workspace_operation> operations;
            std::string                           parse_error;
            if (!lsp::parse_workspace_edit(edit, operations, parse_error)) {
                throw soft_error(parse_error + "\n");
            }
            if (!force) {
                auto const      base = context.env().git_root.empty() ? resolved.root : context.env().git_root;
                std::error_code error;
                auto const      canonical_base = std::filesystem::weakly_canonical(base, error);
                auto const      base_path      = error ? base : canonical_base;
                for (auto const& operation : operations) {
                    std::error_code path_ec;
                    auto const      canonical = std::filesystem::weakly_canonical(operation.path, path_ec);
                    auto const      edit_path = path_ec ? operation.path : canonical;
                    auto const      relative  = edit_path.lexically_relative(base_path);
                    if (relative.empty() || relative.native().starts_with("..")) {
                        throw soft_error(std::format(
                          "lsp.rename: the edit touches {} outside {}; pass --force to apply it\n",
                          edit_path.string(),
                          base_path.string()));
                    }
                }
            }

            std::string diff;
            std::string error;
            bool        applied = false;
            if (!lsp::apply_workspace_edit(edit, encoding, dry_run, diff, applied, error)) {
                throw soft_error(error + "\n");
            }

            if (opt.json) {
                co_yield edit.dump(2);
                co_yield std::string_view("\n");
                co_return;
            }
            if (!applied) {
                context.diagnostic_buffer() = "lsp.rename: no changes\n";
                co_return;
            }
            if (dry_run) {
                co_yield std::string_view("[dry-run] the files were not modified\n\n");
            }
            co_yield diff;
        }

        constexpr std::string_view help_lsp_rename =
          R"HELP(Usage: prompt lsp.rename FILE:LINE:COL NEW_NAME [--dry-run] [--json]
       prompt lsp.rename --symbol NAME NEW_NAME [--dry-run] [--json]

Asks the language server to rename the symbol at the position (or the named
symbol) and applies the resulting edits by default. If FILE is omitted, the
first file the chain already mentioned (for example by `.read`) is used; pass
--line/--col for the position. `--dry-run` prints a unified diff and leaves the
files untouched.

Options:
  --symbol NAME     Resolve the name through `workspace/symbol` first
  --dry-run         Show the diff; do not write any file
  --force           Apply even if the edit touches files outside the repository
  --line N          0-based line, when FILE has no :LINE:COL suffix
  --col N           0-based column
  --json            Emit the raw WorkspaceEdit (still applies unless --dry-run)
  --server CMD      Use this language server command instead of the registry
  --lang ID         Pick the server by language id (or extension)
  --config PATH     Read the LSP configuration from PATH
  --timeout SEC     Request timeout in seconds (default 30)
  --no-broker       Run a one-shot server instead of the reusable broker
  --verbose         Show server log messages on stderr
  -h, --help        Show this help
)HELP";

    } // namespace

    std::string lsp_rename_title(tool_title_context const& ctx) {
        auto const symbol = title_flag_value(ctx.args, "--symbol");
        if (!symbol.empty()) {
            return "LSP rename " + std::string(symbol);
        }
        auto const operand =
          first_title_operand(ctx.args, {"--line", "--col", "--server", "--lang", "--config", "--timeout"});
        if (!operand.empty()) {
            return "LSP rename " + title_basename(operand);
        }
        return "LSP rename";
    }

    DANA_TOOL({
      .name           = "lsp.rename",
      .summary        = "Rename a symbol through the language server and apply the edits (or preview "
                        "them with --dry-run).",
      .render_help_fn = help_lsp_rename | dana::as_help,
      .step_fn        = &execute_lsp_rename,
      .title_fn       = &lsp_rename_title,
      .category       = dana::tool_category::code,
      .required       = access::lsp,
    });

} // namespace dana
