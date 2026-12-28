#include "../core/fs.hpp"
#include "../core/git.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/file_scope.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"
#include "core/strings.hpp"

#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace dana {

    namespace {

        using dana::text::join_lines;
        using dana::text::strip_trailing_newlines;

        // Split an already-stripped (\n-free-trailing) string on '\n'; no trailing
        // empty entry — mirrors the `<<< "$var"` here-strings the script feeds to read.
        std::vector<std::string> split_lines(std::string_view text) {
            std::vector<std::string> out;
            if (text.empty()) {
                return out;
            }
            std::size_t start = 0;
            while (true) {
                auto const newline = text.find('\n', start);
                if (newline == std::string_view::npos) {
                    out.emplace_back(text.substr(start));
                    break;
                }
                out.emplace_back(text.substr(start, newline - start));
                start = newline + 1;
                if (start == text.size()) {
                    break;
                }
            }
            return out;
        }

        static node_task execute_git_dirty() {
            // This prompt parses its own flags (not the shared --head parser), and its
            // --head accepts any value verbatim. --help/-h are intercepted by the
            // dispatcher before we run.
            std::optional<std::size_t> head_lines;
            bool                       numbered         = false;
            bool                       filter_staged    = false;
            bool                       filter_unstaged  = false;
            bool                       filter_all       = false;
            bool                       except           = false;
            bool                       output_files     = false;
            bool                       output_diff      = false;
            bool                       output_full      = false;
            bool                       output_full_diff = false;
            bool                       dedup            = true;
            int                        context_lines    = -1;
            std::vector<std::string>   only;
            std::vector<std::string>   exclude;

            for (std::size_t i = 0; i < context.args().size();) {
                std::string_view const arg = context.args()[i];
                if (arg == "--help" || arg == "-h") {
                    ++i; // handled by the dispatcher; unreachable in practice
                } else if (arg == "--only") {
                    if (i + 1 >= context.args().size()) {
                        throw usage_error{"Missing value for --only\n"};
                    }
                    only.emplace_back(context.args()[i + 1]);
                    i += 2;
                } else if (arg == "--exclude") {
                    if (i + 1 >= context.args().size()) {
                        throw usage_error{"Missing value for --exclude\n"};
                    }
                    exclude.emplace_back(context.args()[i + 1]);
                    i += 2;
                } else if (arg == "--head") {
                    if (i + 1 >= context.args().size()) {
                        throw usage_error{"Missing value for --head\n"};
                    }
                    head_lines =
                      static_cast<std::size_t>(std::strtoull(std::string(context.args()[i + 1]).c_str(), nullptr, 10));
                    i += 2;
                } else if (arg == "--context" || arg == "-U") {
                    if (i + 1 >= context.args().size()) {
                        throw usage_error{"Missing value for --context\n"};
                    }
                    context_lines =
                      static_cast<int>(std::strtol(std::string(context.args()[i + 1]).c_str(), nullptr, 10));
                    i += 2;
                } else if (is_number_flag(arg)) {
                    numbered = true;
                    ++i;
                } else if (arg == "--staged" || arg == "-s") {
                    filter_staged = true;
                    ++i;
                } else if (arg == "--uncommitted" || arg == "-u") {
                    filter_unstaged = true;
                    ++i;
                } else if (arg == "--all" || arg == "-a") {
                    filter_all = true;
                    ++i;
                } else if (arg == "--except") {
                    except = true;
                    ++i;
                } else if (arg == "--files" || arg == "-l") {
                    output_files = true;
                    ++i;
                } else if (arg == "--diff" || arg == "-d") {
                    output_diff = true;
                    ++i;
                } else if (arg == "--full" || arg == "-f") {
                    output_full = true;
                    ++i;
                } else if (arg == "--full-diff" || arg == "-F") {
                    output_full_diff = true;
                    ++i;
                } else if (arg == kNoDedupFlag) {
                    dedup = false;
                    ++i;
                } else {
                    throw soft_error{"prompt git-dirty: unknown option: " + std::string(arg) +
                                     "\nTry 'prompt git-dirty --help' for usage.\n"};
                }
            }

            if (!filter_staged && !filter_unstaged && !filter_all) {
                filter_all = true;
            }
            if (!output_files && !output_diff && !output_full && !output_full_diff) {
                output_files = true;
            }

            if (!git::is_inside_worktree()) [[unlikely]] {
                throw soft_error{"prompt git-dirty: Error: Not inside a git repository.\n"};
            }

            std::filesystem::path git_root = context.env().git_root;
            file_filter const     filter   = file_filter::from(context.prior(), context.env()).with(only, exclude);

            // A scope is an implicit pathspec: the git commands only look below it.
            std::string spec;
            if (filter.has_root() && !git_root.empty()) {
                spec = filter.root().string();
            }
            auto const capture_diff = [&](git::diff_target target, bool name_status) {
                git::diff_request request;
                request.target        = target;
                request.name_status   = name_status;
                request.context_lines = context_lines;
                if (!spec.empty()) {
                    request.pathspec.push_back(spec);
                }
                return strip_trailing_newlines(git::diff(".", request));
            };
            auto const capture_untracked = [&] {
                auto const files = spec.empty() ? git::untracked_files(".") : git::untracked_files(".", {spec});
                return strip_trailing_newlines(join_lines(files));
            };

            std::string staged_files;
            std::string staged_diff;
            std::string unstaged_files;
            std::string unstaged_diff;
            std::string untracked_files;

            if (filter_staged) {
                staged_files = capture_diff(git::diff_target::cached, true);
                staged_diff  = capture_diff(git::diff_target::cached, false);
            }
            if (filter_unstaged) {
                unstaged_files  = capture_diff(git::diff_target::workdir, true);
                unstaged_diff   = capture_diff(git::diff_target::workdir, false);
                untracked_files = capture_untracked();
            }
            if (filter_all) {
                staged_files    = capture_diff(git::diff_target::cached, true);
                staged_diff     = capture_diff(git::diff_target::cached, false);
                unstaged_files  = capture_diff(git::diff_target::workdir, true);
                unstaged_diff   = capture_diff(git::diff_target::workdir, false);
                untracked_files = capture_untracked();
            }

            // --except inverts the active filter. The branch order (staged, unstaged,
            // all) matches the script's if/elif/elif, so e.g. --staged --all --except
            // takes the staged branch.
            if (except) {
                if (filter_staged) {
                    unstaged_files  = capture_diff(git::diff_target::workdir, true);
                    unstaged_diff   = capture_diff(git::diff_target::workdir, false);
                    untracked_files = capture_untracked();
                    staged_files.clear();
                    staged_diff.clear();
                } else if (filter_unstaged) {
                    staged_files = capture_diff(git::diff_target::cached, true);
                    staged_diff  = capture_diff(git::diff_target::cached, false);
                    unstaged_files.clear();
                    unstaged_diff.clear();
                    untracked_files.clear();
                } else if (filter_all) {
                    staged_files.clear();
                    staged_diff.clear();
                    unstaged_files.clear();
                    unstaged_diff.clear();
                    untracked_files.clear();
                }
            }

            // The chain's file filter drops whole files from every list and block.
            auto keep = [&](std::string_view filepath) {
                return filter.selected(git_root / std::string(filepath));
            };
            auto const filter_name_status = [&](std::string& list) {
                if (!filter.has_patterns()) {
                    return;
                }
                std::string kept;
                for (auto const& line : split_lines(list)) {
                    std::size_t const      tab = line.find('\t');
                    std::string_view const filepath =
                      tab == std::string::npos ? std::string_view{} : std::string_view(line).substr(tab + 1);
                    if (filepath.empty() || keep(filepath)) {
                        kept += line;
                        kept += '\n';
                    }
                }
                while (!kept.empty() && kept.back() == '\n') {
                    kept.pop_back();
                }
                list = std::move(kept);
            };
            auto const filter_plain = [&](std::string& list) {
                if (!filter.has_patterns()) {
                    return;
                }
                std::string kept;
                for (auto const& line : split_lines(list)) {
                    if (keep(line)) {
                        kept += line;
                        kept += '\n';
                    }
                }
                while (!kept.empty() && kept.back() == '\n') {
                    kept.pop_back();
                }
                list = std::move(kept);
            };
            filter_name_status(staged_files);
            filter_name_status(unstaged_files);
            filter_plain(untracked_files);
            if (filter.has_patterns()) {
                staged_diff   = filter.filter_diff(staged_diff);
                unstaged_diff = filter.filter_diff(unstaged_diff);
            }

            bool const has_content = !staged_files.empty() || !unstaged_files.empty() || !untracked_files.empty();
            if (!has_content) {
                context.diagnostic_buffer() = "No changes found in the repository.\n";
                context.published().set(fact_keys::no_changes, "1");
                co_return;
            }

            std::string output;
            output += '\n'; // the unconditional `echo` after the content check

            file_scope scope(context.prior());

            // Reads GIT_ROOT/filepath as a full file block with the given status
            // ("new" or a name-status code such as "M"); returns false when the file
            // is absent, filtered out, or already emitted. `track` marks a full-file
            // emission for the chain-wide dedup; a diff-only mode passes false, since
            // a diff is not the file's content.
            auto emit_file =
              [&](std::string& out, std::string_view filepath, std::string_view status, bool track) -> bool {
                std::filesystem::path const full = git_root / filepath;
                std::error_code             error;
                if (!std::filesystem::is_regular_file(full, error) || error) {
                    return false;
                }
                if (!filter.selected(full)) {
                    return false;
                }
                if (track && dedup && scope.seen(full)) {
                    return false;
                }
                auto const name    = full.filename();
                auto const content = read_file(full);
                if (track) {
                    scope.mark(full);
                }
                std::string const header = status == "new" ? std::format("File: {} (new)\n\n", filepath)
                                                           : std::format("File: {} (status: {})\n\n", filepath, status);
                std::string const body =
                  fenced_file_body(infer_lang(name), number_lines(trim_context_nl(content, head_lines), numbered));
                out += render_file_block(
                  filepath,
                  header,
                  body,
                  {
                    {"status", std::string(status)},
                },
                  context.api_mode());
                return true;
            };

            // Add a heading only when at least one file block made it into the body,
            // so an untracked symlink or an already-emitted file does not leave an
            // empty "Untracked files:" heading behind.
            auto const append_section = [&](std::string_view heading, std::string const& body) {
                if (!body.empty()) {
                    output += heading;
                    output += body;
                }
            };

            // Iterate a name-status list ("M\tpath" per line), splitting on the first
            // tab exactly like `IFS=$'\t' read -r status filepath`.
            auto const each_name_status = [&](std::string_view files, auto&& function) {
                for (auto const& line : split_lines(files)) {
                    std::size_t const tab      = line.find('\t');
                    std::string const status   = line.substr(0, tab);
                    std::string const filepath = (tab == std::string::npos) ? std::string{} : line.substr(tab + 1);
                    function(status, filepath);
                }
            };

            if (output_files) {
                if (!staged_files.empty()) {
                    output += "Staged changes:\n```text\n" + staged_files + "\n```\n\n";
                }
                if (!unstaged_files.empty()) {
                    output += "Unstaged changes:\n```text\n" + unstaged_files + "\n```\n\n";
                }
                if (!untracked_files.empty()) {
                    output += "Untracked files:\n```text\n" + untracked_files + "\n```\n\n";
                }
            } else if (output_diff) {
                if (!staged_diff.empty()) {
                    output +=
                      std::format("Staged diff:\n\n```diff\n{}```\n\n", trim_context_nl(staged_diff, head_lines));
                }
                if (!unstaged_diff.empty()) {
                    output +=
                      std::format("Unstaged diff:\n\n```diff\n{}```\n\n", trim_context_nl(unstaged_diff, head_lines));
                }
                std::string body;
                for (auto const& filepath : split_lines(untracked_files)) {
                    emit_file(body, filepath, "new", false);
                }
                append_section("Untracked files:\n\n", body);
            } else if (output_full) {
                std::string body;
                each_name_status(staged_files, [&](std::string_view const status, std::string_view const filepath) {
                    emit_file(body, filepath, status, true);
                });
                append_section("Staged files:\n\n", body);

                body.clear();
                each_name_status(unstaged_files, [&](std::string_view const status, std::string_view const filepath) {
                    emit_file(body, filepath, status, true);
                });
                append_section("Unstaged files:\n\n", body);

                body.clear();
                for (auto const& filepath : split_lines(untracked_files)) {
                    emit_file(body, filepath, "new", true);
                }
                append_section("Untracked files:\n\n", body);
            } else if (output_full_diff) {
                std::string body;
                each_name_status(staged_files, [&](std::string_view const status, std::string_view filepath) {
                    emit_file(body, filepath, status, true);
                });
                append_section("Staged files:\n\n", body);
                if (!staged_diff.empty()) {
                    output += std::format("Diffs:\n\n```diff\n{}```\n\n", trim_context_nl(staged_diff, head_lines));
                }

                body.clear();
                each_name_status(unstaged_files, [&](std::string_view const status, std::string_view const filepath) {
                    emit_file(body, filepath, status, true);
                });
                append_section("Unstaged files:\n\n", body);
                if (!unstaged_diff.empty()) {
                    output += std::format("Diffs:\n\n```diff\n{}```\n\n", trim_context_nl(unstaged_diff, head_lines));
                }

                body.clear();
                for (auto const& filepath : split_lines(untracked_files)) {
                    emit_file(body, filepath, "new", true);
                }
                append_section("Untracked files:\n\n", body);
            }

            // A name-status list can name files that emit nothing (an untracked
            // symlink, a file already emitted, a path that vanished). If the output
            // is only the leading newline, treat it as no changes rather than handing
            // an empty template to a later sink.
            if (output.find_first_not_of("\n \t") == std::string::npos) {
                context.diagnostic_buffer() = "No changes found in the repository.\n";
                context.published().set(fact_keys::no_changes, "1");
                co_return;
            }

            co_yield output;
            context.published().set(fact_keys::files, scope.fact());
        }

        static std::string render_help_git_dirty() {
            std::string out;
            out += R"EOF(Usage: prompt git-dirty [OPTIONS]

Show uncommitted/changed files in the current Git repository.
By default it lists all staged and unstaged changes (--all --files);
the options below switch to diffs or full file contents.

FILTER OPTIONS (what to show):
  --staged, -s           Only staged (cached) changes
  --uncommitted, -u      Only unstaged working tree changes
  --all, -a              Both staged and unstaged (default)
  --except               Invert the active filter
                         e.g. --staged --except = everything except staged
                              --all --except    = nothing (no filter)

FILE FILTER OPTIONS (which paths):
  --only PATTERN         Keep only matching files/directories (repeatable)
  --exclude PATTERN      Drop matching files/directories (repeatable)
                         These add to the chain-wide `.files.only` /
                         `.files.exclude` filters.

OUTPUT OPTIONS (how to show):
  --files, -l            List filenames with status (default)
  --diff, -d             Show only the diffs
  --full, -f             Show full file contents
  --full-diff, -F        Show full files + diff context (@@ hunks with +/-)
  --context N, -U N      Diff context lines (default 3; 0 shows only changed lines)

OTHER:
)EOF";
            out += file_options_help("embedded context", true);
            out += R"EOF(
DEFAULTS: --all --files

EXAMPLES:
  prompt git-dirty                          # All changes, file list
  prompt git-dirty --staged --diff          # Staged diffs only
  prompt git-dirty --uncommitted --full     # Full contents of unstaged files
  prompt git-dirty --staged --except        # Everything except staged
  prompt git-dirty --full-diff              # Full files with diff markers
)EOF";
            return out;
        }
    } // namespace

    std::string git_dirty_title(tool_title_context const& ctx) {
        bool diff        = false;
        bool full        = false;
        bool full_diff   = false;
        bool files       = false;
        bool staged      = false;
        bool uncommitted = false;
        for (auto const arg : ctx.args) {
            if (arg == "--diff" || arg == "-d") {
                diff = true;
            } else if (arg == "--full" || arg == "-f") {
                full = true;
            } else if (arg == "--full-diff" || arg == "-F") {
                full_diff = true;
            } else if (arg == "--files" || arg == "-l") {
                files = true;
            } else if (arg == "--staged" || arg == "-s") {
                staged = true;
            } else if (arg == "--uncommitted" || arg == "-u") {
                uncommitted = true;
            }
        }
        if (full_diff) {
            return "Git full diff";
        }
        if (full) {
            return "Git full files";
        }
        if (diff) {
            return "Git diff";
        }
        if (files) {
            return "Git dirty files";
        }
        if (staged) {
            return "Git staged changes";
        }
        if (uncommitted) {
            return "Git uncommitted changes";
        }
        return "Git dirty";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "git-dirty",
      .summary        = "Show uncommitted/changed files in the current Git repository. By default it lists all staged "
                        "and unstaged changes (--all --files); the options below switch to diffs or full file contents.",
      .render_help_fn = &render_help_git_dirty,
      .step_fn        = &execute_git_dirty,
      .title_fn       = &git_dirty_title,
      .files          = file_effect::embeds,
      .category       = dana::tool_category::git,
    });

} // namespace dana
