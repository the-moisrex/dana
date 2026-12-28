#include "../runtime/basic_context.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <filesystem>
#include <ostream>
#include <string>
#include <string_view>
#include <system_error>

namespace dana {

    namespace {

        constexpr std::string_view kSummary =
          "Restrict every file prompt in the same batch to one directory (fuzzy-picked when no directory is given).";

        node_task execute_files_scope() {
            file_filter const filter = file_filter::from(context.prior(), context.env());

            bool        clear = false;
            bool        list  = false;
            std::string wanted;

            for (auto const arg : context.args()) {
                if (arg == "--clear") {
                    clear = true;
                } else if (arg == "--list") {
                    list = true;
                } else if (arg.size() > 1 && arg.front() == '-') {
                    throw usage_error{"files.scope: unknown option " + std::string(arg)};
                } else if (wanted.empty()) {
                    wanted = std::string(arg);
                } else {
                    throw usage_error{"files.scope: at most one DIRECTORY"};
                }
            }

            std::filesystem::path root;
            if (clear) {
                root.clear();
            } else if (!wanted.empty()) {
                auto const resolved = filter.resolve(context.env(), wanted);
                if (!resolved) {
                    throw usage_error{"files.scope: directory not found: " + wanted};
                }
                std::error_code error;
                if (!std::filesystem::is_directory(*resolved, error) || error) {
                    throw usage_error{"files.scope: not a directory: " + wanted};
                }
                root = std::filesystem::absolute(*resolved, error).lexically_normal();
                if (error) {
                    root = resolved->lexically_normal();
                }
            } else {
                auto const picked = select_directories(context.env(), filter);
                if (picked.empty()) {
                    context.diagnostic_buffer() = "files.scope: no directory selected\n";
                    co_return;
                }
                std::error_code error;
                root = std::filesystem::absolute(picked.front(), error).lexically_normal();
                if (error) {
                    root = picked.front().lexically_normal();
                }
            }

            context.published().set(fact_keys::file_root, root.generic_string());

            if (list || clear) {
                context.diagnostic_buffer() =
                  clear ? "files.scope: cleared\n" : "files.scope: " + root.generic_string() + "\n";
            }
        }

        constexpr std::string_view help_files_scope = R"HELP(Usage: prompt .files.scope [DIRECTORY]
       prompt .files.scope --clear | --list

Restrict every file prompt in the same batch to DIRECTORY: it becomes the
default search path of `.grep`, `.glob`, `.files.grep` and `.read.grep`, the
candidate root of `.files`' and `.git.files`' `fzf` picker, the first place a
relative FILE argument is resolved, and (for the git prompts) an implicit
pathspec, so `.git-dirty`, `.git.diff`, `.verify` and `.commit` only see files
below it. The scope is batch-wide, so it applies even when written after the
file prompts it affects (a sink such as `.ai.*` still ends the batch).
`.files.only` and `.files.exclude` narrow the files within it.

DIRECTORY is resolved like any file argument (exact path, git root, then a
fuzzy match). With no DIRECTORY, `fzf -m` opens over the directories. Repeated
invocations replace the scope (the last one in the batch wins).

Options:
  --clear        Drop the scope
  --list         Print the effective scope on stderr
  -h, --help     Show this help

Examples:
  prompt .files.scope tools/src .files
  prompt .files.scope src .grep TODO
  prompt .files.scope .files src            # pick the scope with fzf
)HELP";

    } // namespace

    std::string files_scope_title(tool_title_context const& ctx) {
        for (auto const arg : ctx.args) {
            if (arg == "--clear") {
                return "Clear file scope";
            }
            if (arg == "--list") {
                return "List file scope";
            }
        }
        auto const operand = first_title_operand(ctx.args);
        if (!operand.empty()) {
            return "Scope " + title_basename(operand);
        }
        return "Set file scope";
    }

    DANA_TOOL({
      .name           = "files.scope",
      .summary        = kSummary,
      .render_help_fn = help_files_scope | dana::as_help,
      .step_fn        = &execute_files_scope,
      .title_fn       = &files_scope_title,
      .files          = file_effect::filters,
      .category       = dana::tool_category::core,
    });

} // namespace dana
