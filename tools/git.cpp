#include "core/git.hpp"

#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace dana {

    namespace {

        // Port of `git status --short | head -20` (direct to stdout, not captured):
        // the first n complete \n-terminated lines, verbatim.
        std::string head_lines_raw(std::string_view s, std::size_t n) {
            std::size_t pos   = 0;
            std::size_t count = 0;
            while (pos < s.size() && count < n) {
                auto const nl = s.find('\n', pos);
                if (nl == std::string_view::npos) {
                    return std::string(s);
                }
                pos = nl + 1;
                ++count;
            }
            return std::string(s.substr(0, pos));
        }

    } // namespace

    static void execute_git_impl(basic_context& v) {
        auto opts = file_options_or_throw(v);

        // parse_arguments leaves the non-flag files in ARGS (with --head N removed).
        auto files = positional_args(v);

        std::string output;
        output += R"PROMPT(You are a git expert. Help with the following git-related task.

Provide:
1. The exact git commands to run, in order.
2. A brief explanation of what each command does and why.
3. Common pitfalls or things that could go wrong at each step.
4. If a task description is provided, implement exactly that.

Common scenarios you can help with:
- Merge conflict resolution strategies
- Interactive rebase workflows
- Bisecting to find problematic commits
- Setting up git hooks and workflows
- Recovering from mistakes (reset, reflog, cherry-pick)
- Repository maintenance (gc, prune, shallow clone management)
- Branch management and cleanup
- Cherry-picking and conflict resolution

)PROMPT";

        // Embed git status context if in a git repo.
        if (git::is_inside_worktree()) {
            output += "Current git context:\n\n```text\n";
            output += std::format("Branch: {}\n", git::current_branch());
            output += "Status:\n";
            output += head_lines_raw(git::status_short(), 20);
            output += "\nRecent commits:\n";
            output += git::log_oneline(10);
            output += "```\n\n";
        }

        // git.sh embeds files with a basename heading (no relative path, no fzf).
        std::string error;
        for (auto const& file : files) {
            std::filesystem::path path(file);
            std::error_code       ec;
            if (std::filesystem::is_regular_file(path, ec) && !ec) {
                std::string       name    = path.filename().string();
                std::string_view  lang    = infer_lang(path);
                std::string       content = read_file(path);
                std::string const header  = std::format("File: {}\n\n", name);
                std::string const body =
                  fenced_file_body(lang, number_lines(trim_context_nl(content, opts.head_lines), opts.numbered), true);
                output += render_file_block(name, header, body, {}, v.api_mode());
            } else {
                error += std::format("Warning: File '{}' not found.\n", file);
            }
        }

        if (!error.empty()) {
            v.diagnostic_buffer() = std::move(error);
        }
        v.out() = std::move(output);
    }

    static node_task execute_git(basic_context& ctx) {
        execute_git_impl(ctx);
        co_return;
    }

    static void render_help_git(std::ostream& os) {
        os << file_usage_help("git", "[FILE...]", "echo \"task description\"") << R"EOF(
Git workflow assistance prompt.
Helps with branching strategies, merge conflicts, rebasing, bisecting, and other git operations.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "git",
      .summary        = "Git workflow assistance prompt. Helps with branching strategies, merge conflicts, rebasing, "
                        "bisecting, and other git operations.",
      .render_help_fn = &render_help_git,
      .step_fn        = &execute_git,
      .category       = dana::tool_category::git,
    });

} // namespace dana
