#include "../runtime/errors.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/tool_registry.hpp"

#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    namespace {

        constexpr std::string_view kSummary =
          "Restrict every file prompt in the same batch to the given files or directories (fuzzy-picked when no "
          "pattern is given).";

        void execute_files_only_impl(basic_context& v) {
            file_filter const filter = file_filter::from(v.prior(), v.env());

            bool                     clear = false;
            bool                     list  = false;
            std::vector<std::string> patterns;

            for (auto const arg : v.args()) {
                if (arg == "--clear") {
                    clear = true;
                } else if (arg == "--list") {
                    list = true;
                } else if (arg.size() > 1 && arg.front() == '-') {
                    throw usage_error{"files.only: unknown option " + std::string(arg)};
                } else {
                    patterns.emplace_back(arg);
                }
            }

            if (clear) {
                patterns.clear();
            } else if (patterns.empty() && !list) {
                // Add another AND group: the picker must show every non-excluded
                // candidate, not only the files the earlier groups already allow.
                for (auto const& picked : select_files(v.env(), filter.without_includes())) {
                    patterns.push_back(display_path(v.env(), picked));
                }
                if (patterns.empty()) {
                    v.diagnostic_buffer() = "files.only: no files selected\n";
                    return;
                }
            }

            auto const fact = clear ? std::string{} : filter.include_fact(patterns);
            v.published().set(fact_keys::included_files, fact);

            if (list || clear) {
                std::string report = clear ? "files.only: cleared\n" : "files.only:\n";
                if (!clear) {
                    auto const  groups      = filter.include_groups();
                    std::size_t group_index = 0;
                    for (auto const& group : groups) {
                        if (group_index != 0) {
                            report += "  --\n";
                        }
                        for (auto const& pattern : group) {
                            report += "  " + pattern + "\n";
                        }
                        ++group_index;
                    }
                    if (!patterns.empty()) {
                        if (group_index != 0) {
                            report += "  --\n";
                        }
                        for (auto const& pattern : patterns) {
                            report += "  " + pattern + "\n";
                        }
                    }
                }
                v.diagnostic_buffer() = std::move(report);
            }
        }

        static node_task execute_files_only(basic_context& ctx) {
            execute_files_only_impl(ctx);
            co_return;
        }

        void complete_files_only(completion_request const& req, std::ostream& os) {
            write_file_candidates(os, req.prefix, req.git_root, req.prior_args);
        }

        void render_help_files_only(std::ostream& os) {
            os << R"EOF(Usage: prompt .files.only [PATTERN...]
       prompt .files.only --clear | --list

Restrict every file prompt in the same batch to the given files, directories
and globs: `.files`, `.read`, `.files.grep`, `.read.grep`, `.grep`, `.glob`,
`.git.files`, `.git-dirty`, `.git.diff`, `.git.worktree.*`, `.verify`, `.commit`
and the other prompts that select or embed files. The filter is batch-wide, so
it applies even when written after the file prompts it affects (a sink such as
`.ai.*` still ends the batch).

A PATTERN is matched against a file's absolute path, its path relative to the
git root, its path relative to `.files.scope`, and its basename. `*` and `?` are
wildcards; a pattern that names a directory includes everything below it, and a
bare name matches a directory of that name anywhere in the tree.

Patterns in one invocation are OR-ed. Repeated invocations are AND-ed: each
`.files.only` adds another group that a file must also match. `.files.exclude`
still wins over inclusion.

With no PATTERN, `fzf -m` opens over the candidate files and the picked ones
become a new group.

Options:
  --clear        Drop every inclusion group
  --list         Print the effective inclusion groups on stderr
  -h, --help     Show this help

Examples:
  prompt .files.only src tools/verify.cpp .files
  prompt .files.only '*.cpp' .files.only prompts .grep TODO
  prompt .files.only .files src            # pick a group with fzf
)EOF";
        }

    } // namespace

    DANA_TOOL({
      .name           = "files.only",
      .summary        = kSummary,
      .render_help_fn = &render_help_files_only,
      .step_fn        = &execute_files_only,
      .complete_fn    = &complete_files_only,
      .files          = file_effect::filters,
      .category       = dana::tool_category::core,
    });

} // namespace dana
