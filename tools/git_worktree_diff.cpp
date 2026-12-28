#include "../core/git.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"
#include "core/strings.hpp"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    namespace {

        using dana::text::strip_trailing_newlines;

        // Detect the base branch exactly like the script: upstream (@{u}), falling
        // back to origin/main. `|| true` means a failing rev-parse yields "".
        std::string detect_base_branch(std::string_view given) {
            if (!given.empty()) {
                return std::string(given);
            }
            std::string upstream = git::upstream_branch();
            if (upstream.empty()) {
                return "origin/main";
            }
            return upstream;
        }

        static node_task execute_git_worktree_diff() {
            auto const head_lines = head_lines_or_throw();

            if (!git::is_inside_worktree()) [[unlikely]] {
                throw soft_error{"prompt git.worktree.diff: Error: Not inside a git repository.\n"};
            }

            // Custom flags: --not <commit>, --base <branch>; everything else is a file.
            auto rest = positional_args();

            std::string              base_branch;
            std::string              not_commit;
            std::vector<std::string> files;
            for (std::size_t i = 0; i < rest.size();) {
                if (rest[i] == "--not") {
                    if (i + 1 >= rest.size()) {
                        throw usage_error{"Missing value for --not\n"};
                    }
                    not_commit  = rest[i + 1];
                    i          += 2;
                } else if (rest[i] == "--base") {
                    if (i + 1 >= rest.size()) {
                        throw usage_error{"Missing value for --base\n"};
                    }
                    base_branch  = rest[i + 1];
                    i           += 2;
                } else {
                    files.push_back(rest[i]);
                    ++i;
                }
            }

            base_branch = detect_base_branch(base_branch);

            file_filter const filter = file_filter::from(context.prior(), context.env());
            std::string       spec;
            if (filter.has_root() && !context.env().git_root.empty()) {
                spec = filter.root().string();
            }

            git::diff_request request;
            request.target           = git::diff_target::revision;
            request.revision         = base_branch;
            request.exclude_revision = not_commit;
            if (!files.empty()) {
                for (auto const& file : files) {
                    if (filter.selected(context.env().git_root / file)) {
                        request.pathspec.push_back(file);
                    }
                }
            } else if (!spec.empty()) {
                request.pathspec.push_back(spec);
            }

            std::string diff_output = strip_trailing_newlines(git::diff(".", request));
            diff_output             = filter.filter_diff(diff_output);
            if (!diff_output.empty()) {
                std::string output;
                output += std::format("Diffs ({}..HEAD):\n", base_branch);
                output += "\n```diff\n";
                output += trim_context_nl(diff_output, head_lines);
                output += "```\n";
                co_yield output;
                co_return;
            }
            context.diagnostic_buffer() = "No diffs found between current branch and " + base_branch + ".\n";
        }

        constexpr std::string_view help_git_worktree_diff =
          R"HELP(Usage: prompt git.worktree.diff [--not <commit>] [--base <branch>] [--head N] [FILE...]

Shows Git diffs for files changed since the upstream branch.
By default, compares against the upstream tracking branch (or origin/main).
Explicit FILE arguments restrict the diff to only those files.

Options:
  --not <commit>   Exclude a commit (and its ancestors) from the diff
  --base <branch>  Base branch to compare against (default: upstream or origin/main)
  --head N         Keep only the first N lines of embedded context
)HELP";
    } // namespace

    std::string git_worktree_diff_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args, {"--not", "--base", "--head", "--input-head"});
        if (!operand.empty()) {
            return "Worktree diff " + title_basename(operand);
        }
        return "Worktree diff";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "git.worktree.diff",
      .summary        = "Shows Git diffs for files changed since the upstream branch. By default, compares against the "
                        "upstream tracking branch (or origin/main). Explicit FILE arguments restrict the diff to only "
                        "those files.",
      .render_help_fn = help_git_worktree_diff | dana::as_help,
      .step_fn        = &execute_git_worktree_diff,
      .title_fn       = &git_worktree_diff_title,
      .category       = dana::tool_category::git,
    });

} // namespace dana
