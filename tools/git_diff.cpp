#include "../core/fs.hpp"
#include "../core/git.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"
#include "core/strings.hpp"

#include <cstddef>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace dana {

    namespace {

        using dana::text::strip_trailing_newlines;

        using dana::text::join_lines;

        static node_task execute_git_diff() {
            auto const opts = file_options_or_throw();

            if (!git::is_inside_worktree()) [[unlikely]] {
                throw soft_error{"prompt git.diff: Error: Not inside a git repository.\n"};
            }

            auto const        files  = positional_args();
            file_filter const filter = file_filter::from(context.prior(), context.env());

            std::filesystem::path const git_root = context.env().git_root;

            // A scope is an implicit pathspec.
            std::string spec;
            if (filter.has_root() && !git_root.empty()) {
                spec = filter.root().lexically_relative(git_root).generic_string();
                if (spec == ".") {
                    spec.clear();
                }
            }

            std::string output;
            if (!files.empty()) {
                std::vector<std::string> pathspec;
                for (auto const& file : files) {
                    if (filter.selected(git_root / file)) {
                        pathspec.push_back(file);
                    }
                }
                std::string diff_output = strip_trailing_newlines(
                  git::diff(".", {.target = git::diff_target::workdir, .pathspec = std::move(pathspec)}));
                diff_output = filter.filter_diff(diff_output);
                if (!diff_output.empty()) {
                    output += "Diffs:\n\n```diff\n";
                    output += trim_context_nl(diff_output, opts.head_lines);
                    output += "```\n";
                } else {
                    context.diagnostic_buffer() = "No diffs found for the specified files.\n";
                    co_return;
                }
            } else {
                std::vector<std::string> pathspec;
                if (!spec.empty()) {
                    pathspec.push_back(spec);
                }
                std::string unstaged_diff =
                  strip_trailing_newlines(git::diff(".", {.target = git::diff_target::workdir, .pathspec = pathspec}));
                auto const        untracked_files = git::untracked_files(".", pathspec);
                std::string const untracked       = strip_trailing_newlines(join_lines(untracked_files));

                unstaged_diff = filter.filter_diff(unstaged_diff);

                if (!unstaged_diff.empty()) {
                    output += "Unstaged changes:\n\n```diff\n";
                    output += trim_context_nl(unstaged_diff, opts.head_lines);
                    output += "```\n\n";
                }

                if (!untracked.empty()) {
                    output            += "Untracked files:\n\n";
                    // `while IFS= read -r filepath; do ... done <<< "$untracked"` — the
                    // <<< adds one trailing newline, so split the stripped list on \n.
                    std::size_t start  = 0;
                    while (start <= untracked.size()) {
                        std::size_t const newline = untracked.find('\n', start);
                        std::string const filepath =
                          (newline == std::string::npos)
                            ? untracked.substr(start)
                            : untracked.substr(start, newline - start);
                        std::error_code             error;
                        std::filesystem::path const full = std::filesystem::absolute(filepath, error);
                        if (!filepath.empty() && !error && std::filesystem::is_regular_file(full, error) && !error &&
                            filter.selected(full))
                        {
                            auto const        lang    = infer_lang(std::string_view{filepath.data(), filepath.size()});
                            std::string const content = read_file(full);
                            std::string const header  = std::format("File: {} (new)\n\n", filepath);
                            std::string const body =
                              fenced_file_body(lang,
                                               number_lines(trim_context_nl(content, opts.head_lines), opts.numbered));
                            output += render_file_block(
                              filepath,
                              header,
                              body,
                              {
                                {"status", "new"},
                            },
                              context.api_mode());
                        }
                        if (newline == std::string::npos) {
                            break;
                        }
                        start = newline + 1;
                    }
                }

                if (unstaged_diff.empty() && untracked.empty()) {
                    context.diagnostic_buffer() = "No changes found in the working tree.\n";
                    co_return;
                }
            }

            co_yield output;
        }

        static std::string render_help_git_diff() {
            std::string out;
            out += file_usage_help("git.diff", "[FILE...]", "");
            out += R"EOF(
Shows Git diffs for the specified files.
If no files are provided, shows all unstaged changes and untracked files.

Options:
)EOF";
            out += file_options_help("embedded context");
            return out;
        }
    } // namespace

    std::string git_diff_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args, {"--head", "--input-head"});
        if (!operand.empty()) {
            return "Git diff " + title_basename(operand);
        }
        return "Git diff";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "git.diff",
      .summary        = "Shows Git diffs for the specified files. If no files are provided, shows all unstaged changes "
                        "and untracked files.",
      .render_help_fn = &render_help_git_diff,
      .step_fn        = &execute_git_diff,
      .title_fn       = &git_diff_title,
      .category       = dana::tool_category::git,
    });

} // namespace dana
