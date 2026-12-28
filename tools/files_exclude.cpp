#include "../runtime/basic_context.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <algorithm>
#include <format>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    namespace {

        constexpr std::string_view kSummary =
          "Exclude files from every file prompt in the same batch (fuzzy-picked when no pattern is given).";

        node_task execute_files_exclude() {
            file_filter const filter = file_filter::from(context.prior(), context.env());

            bool                     clear = false;
            bool                     list  = false;
            std::vector<std::string> patterns;

            for (auto const arg : context.args()) {
                if (arg == "--clear") {
                    clear = true;
                } else if (arg == "--list") {
                    list = true;
                } else if (arg.size() > 1 && arg.front() == '-') {
                    throw usage_error{"files.exclude: unknown option " + std::string(arg)};
                } else {
                    patterns.emplace_back(arg);
                }
            }

            if (clear) {
                patterns.clear();
            } else if (patterns.empty() && !list) {
                // No pattern names a file to exclude: pick them.
                for (auto const& picked : select_files(context.env(), filter)) {
                    patterns.push_back(display_path(context.env(), picked));
                }
                if (patterns.empty()) {
                    context.diagnostic_buffer() = "files.exclude: no files selected\n";
                    co_return;
                }
            }

            auto const fact = clear ? std::string{} : filter.exclude_fact(patterns);
            context.published().set(fact_keys::excluded_files, fact);

            if (list || clear) {
                std::string report = clear ? "files.exclude: cleared\n" : "files.exclude:\n";
                if (!clear) {
                    for (auto const& pattern : patterns) {
                        report += "  " + pattern + "\n";
                    }
                    for (auto const pattern : filter.exclude()) {
                        if (std::ranges::find(patterns, pattern) == patterns.end()) {
                            report += "  ";
                            report += pattern;
                            report += '\n';
                        }
                    }
                }
                context.diagnostic_buffer() = std::move(report);
            }
        }

        constexpr std::string_view help_files_exclude = R"HELP(Usage: prompt .files.exclude [PATTERN...]
       prompt .files.exclude --clear | --list

Exclude files from every file prompt in the same batch: `.files`, `.read`,
`.files.grep`, `.read.grep`, `.grep`, `.glob`, `.git.files`, `.git-dirty`,
`.git.diff`, `.git.worktree.*`, `.verify`, `.commit` and the other prompts that
select or embed files. The filter is batch-wide, so it applies even when written
after the file prompts it affects (a sink such as `.ai.*` still ends the batch).

A PATTERN is matched against a file's absolute path, its path relative to the
git root, its path relative to `.files.scope`, and its basename. `*` and `?` are
wildcards; a pattern that names a directory excludes everything below it, and a
bare name matches a directory of that name anywhere in the tree.

With no PATTERN, `fzf -m` opens over the candidate files and the picked ones are
excluded. Repeated invocations accumulate: each publishes the union of the
previous exclusions and its own. An exclusion wins over `.files.only`.

Options:
  --clear        Drop every exclusion
  --list         Print the effective exclusions on stderr
  -h, --help     Show this help

Examples:
  prompt .files.exclude '*.test.cpp' .files src
  prompt .files.exclude tests/ vendor/ .read.grep TODO
  prompt .files.exclude .files src            # pick the exclusions with fzf
)HELP";

    } // namespace

    std::string files_exclude_title(tool_title_context const& ctx) {
        for (auto const arg : ctx.args) {
            if (arg == "--clear") {
                return "Clear file filter";
            }
            if (arg == "--list") {
                return "List file filter";
            }
        }
        auto const operand = first_title_operand(ctx.args);
        if (!operand.empty()) {
            return "Exclude " + std::string(operand);
        }
        return "Exclude files";
    }

    DANA_TOOL({
      .name           = "files.exclude",
      .summary        = kSummary,
      .render_help_fn = help_files_exclude | dana::as_help,
      .step_fn        = &execute_files_exclude,
      .title_fn       = &files_exclude_title,
      .files          = file_effect::filters,
      .category       = dana::tool_category::core,
    });

} // namespace dana
