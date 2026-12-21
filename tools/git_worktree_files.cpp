#include "../core/fs.hpp"
#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/file_scope.hpp"
#include "../runtime/tool_registry.hpp"
#include "core/git.hpp"
#include "core/strings.hpp"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace dana {

    namespace {

        using dana::text::strip_trailing_newlines;

        // Split a newline-separated name list into its non-empty entries.
        using dana::text::split_lines;

        std::string detect_base_branch(std::string_view const given) {
            if (!given.empty()) {
                return std::string(given);
            }
            std::string upstream = git::upstream_branch();
            if (upstream.empty()) {
                return "origin/main";
            }
            return upstream;
        }

    } // namespace

    static void execute_git_worktree_files_impl(basic_context& v) {
        auto opts = file_options_or_throw(v);

        if (!git::is_inside_worktree()) [[unlikely]] {
            throw soft_error{"prompt git.worktree.files: Error: Not inside a git repository.\n"};
        }

        auto rest = positional_args(v);

        std::string              base_branch;
        std::string              not_commit;
        std::vector<std::string> files;
        for (std::size_t i = 0; i < rest.size();) {
            if (rest.at(i) == "--not") {
                if (i + 1 >= rest.size()) {
                    throw usage_error{"Missing value for --not\n"};
                }
                not_commit  = rest[i + 1];
                i          += 2;
            } else if (rest.at(i) == "--base") {
                if (i + 1 >= rest.size()) {
                    throw usage_error{"Missing value for --base\n"};
                }
                base_branch  = rest[i + 1];
                i           += 2;
            } else {
                files.push_back(rest.at(i));
                ++i;
            }
        }

        base_branch = detect_base_branch(base_branch);

        file_filter const filter = file_filter::from(v.prior(), v.env());
        std::string       spec;
        if (filter.has_root() && !v.env().git_root.empty()) {
            spec = filter.root().string();
        }

        std::vector<std::string> changed_files;
        if (!files.empty()) {
            changed_files = files;
        } else {
            git::diff_request request;
            request.target           = git::diff_target::revision;
            request.revision         = base_branch;
            request.exclude_revision = not_commit;
            request.name_only        = true;
            if (!spec.empty()) {
                request.pathspec.push_back(spec);
            }
            changed_files = split_lines(git::diff(".", request));
        }

        if (filter.has_patterns()) {
            std::erase_if(changed_files, [&](std::string_view file) {
                return !filter.selected(v.env().git_root / file);
            });
        }

        if (changed_files.empty()) {
            v.out().clear();
            v.diagnostic_buffer() = "No changed files found between current branch and " + base_branch + ".\n";
            return;
        }

        std::optional<std::filesystem::path> git_root;
        if (!v.env().git_root.empty()) {
            git_root = v.env().git_root;
        }

        std::string output;
        std::string error;
        file_scope  scope(v.prior());
        for (auto const& file : changed_files) {
            auto resolved = resolve_input_file(v.env(), file);
            if (!resolved) {
                error += std::format("prompt git.worktree.files: file not found: {}\n", file);
                continue;
            }
            if (::access(resolved->c_str(), R_OK) != 0) {
                error += "prompt git.worktree.files: file not readable: \"" + file + "\"; resolved to \"" +
                         resolved->string() + "\"\n";
                continue;
            }
            if (opts.dedup && scope.seen(*resolved)) {
                continue;
            }
            if (!filter.selected(*resolved)) {
                continue;
            }

            auto const rel  = fs::relative_path(*resolved, git_root);
            auto const lang = infer_lang(resolved->filename());
            auto const raw  = read_file(*resolved);
            if (strip_trailing_newlines(raw).empty()) {
                continue;
            }

            scope.mark(*resolved);
            std::string     header = std::format("File {}", rel.string());
            file_attributes attrs;
            if (opts.head_lines) {
                header += " (first " + std::to_string(*opts.head_lines) + " lines)";
                attrs.emplace_back("lines", std::format("1-{}", *opts.head_lines));
            }
            header += "\n\n";
            std::string const body =
              fenced_file_body(lang, number_lines(trim_context_nl(raw, opts.head_lines), opts.numbered), true);
            output += render_file_block(rel.string(), header, body, attrs, v.api_mode());
        }

        if (!error.empty()) {
            v.diagnostic_buffer() = std::move(error);
        }
        v.out() = std::move(output);
        v.published().set(fact_keys::files, scope.fact());
    }

    static node_task execute_git_worktree_files(basic_context& ctx) {
        execute_git_worktree_files_impl(ctx);
        co_return;
    }

    static void render_help_git_worktree_files(std::ostream& os) {
        os << file_usage_help("git.worktree.files", "[FILE...]", "", "[--not <commit>] [--base <branch>]") << R"EOF(
Embeds files changed since the upstream branch as Markdown code blocks.
By default, compares against the upstream tracking branch (or origin/main).
Explicit FILE arguments restrict embedding to only those changed files.

Options:
)EOF" << file_options_help("each embedded file")
           << R"EOF(  --not <commit>   Exclude a commit (and its ancestors) from the diff
  --base <branch>  Base branch to compare against (default: upstream or origin/main)
)EOF";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "git.worktree.files",
      .summary        = "Embeds files changed since the upstream branch as Markdown code blocks. By default, compares "
                        "against the upstream tracking branch (or origin/main). Explicit FILE arguments restrict "
                        "embedding to only those changed files.",
      .render_help_fn = &render_help_git_worktree_files,
      .step_fn        = &execute_git_worktree_files,
      .files          = file_effect::embeds,
      .category       = dana::tool_category::git,
    });

} // namespace dana
