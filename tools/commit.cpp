#include "../core/git.hpp"
#include "../core/strings.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <array>
#include <cstddef>
#include <exception>
#include <format>
#include <initializer_list>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana {

    namespace {

        struct commit_options {
            std::vector<std::string> exclude;
            std::vector<std::string> only;
            bool                     prompt_only = false;
            bool                     apply       = false;
            bool                     apply_all   = false;
        };

        [[nodiscard]] commit_options parse_commit_options(text::string_views const& args) {
            using namespace std::string_view_literals;

            constexpr auto opt_prompt_only = "--prompt-only"sv;
            constexpr auto opt_apply       = "+apply"sv;
            constexpr auto opt_apply_all   = "+apply-all"sv;
            constexpr auto opt_only        = "--only"sv;
            constexpr auto opt_only_prefix = "--only="sv;
            constexpr auto opt_exclude     = "--exclude"sv;
            constexpr auto opt_excl_prefix = "--exclude="sv;

            commit_options    opts{};
            std::size_t const total_args = args.size();

            for (std::size_t i = 0; i < total_args; ++i) {
                std::string_view const arg = args[i];

                if (arg == opt_prompt_only) {
                    opts.prompt_only = true;
                } else if (arg == opt_apply) {
                    opts.apply = true;
                } else if (arg == opt_apply_all) {
                    opts.apply_all = true;
                } else if (arg.starts_with(opt_only_prefix)) {
                    std::string_view val = arg;
                    val.remove_prefix(opt_only_prefix.size());
                    opts.only.emplace_back(val);
                } else if (arg == opt_only) {
                    ++i;
                    if (i >= total_args) [[unlikely]] {
                        throw soft_error{"prompt commit: --only requires a path pattern.\n"};
                    }
                    opts.only.emplace_back(args[i]);
                } else if (arg.starts_with(opt_excl_prefix)) {
                    std::string_view val = arg;
                    val.remove_prefix(opt_excl_prefix.size());
                    opts.exclude.emplace_back(val);
                } else if (arg == opt_exclude) {
                    ++i;
                    if (i >= total_args) [[unlikely]] {
                        throw soft_error{"prompt commit: --exclude requires a path pattern.\n"};
                    }
                    opts.exclude.emplace_back(args[i]);
                } else if (arg.size() > 1 && arg.front() == '+') {
                    // A typo like `+apply_all` must not silently become a file
                    // filter: it would look like the flag was accepted.
                    throw soft_error{
                      "prompt commit: unknown option '" + std::string(arg) + "'. Use +apply or +apply-all.\n"};
                } else if (arg.size() > 1 && arg.front() == '-') {
                    // Preserve backward compatibility with unknown flags.
                    continue;
                } else {
                    // A bare path is shorthand for --only.
                    opts.only.emplace_back(arg);
                }
            }

            return opts;
        }

        std::string_view commit_instructions() {
            return R"PROMPT(Follow the Conventional Commits specification (e.g., feat:, fix:, docs:, refactor:, chore:).
Keep the subject line concise (under 50 characters) and include a more detailed body if the changes are complex.
Provide the commit message directly, without extra conversational text.

Provide:
1. A concise subject line.
2. A short body explaining what changed and why.
Keep it specific and practical, not generic. Only return copyable commit message.
Do not wrap the message in a code fence or add any other formatting.
)PROMPT";
        }

        std::string commit_title(tool_title_context const& ctx) {
            bool apply       = false;
            bool apply_all   = false;
            bool prompt_only = false;
            for (auto const arg : ctx.args) {
                if (arg == "+apply-all") {
                    apply_all = true;
                } else if (arg == "+apply") {
                    apply = true;
                } else if (arg == "--prompt-only") {
                    prompt_only = true;
                }
            }
            if (prompt_only) {
                return "Write commit message";
            }
            if (apply_all || apply) {
                return "Commit changes";
            }
            return "Commit message";
        }

    } // namespace

    static node_task execute_commit() {
        auto const head_lines = head_lines_or_throw();
        auto const pos_args   = positional_args();
        auto       opts       = parse_commit_options(pos_args);

        // The chain-wide filter: its exclusions and includes join the explicit
        // ones, and a scope becomes an extra AND group.
        file_filter const chain = file_filter::from(context.prior(), context.env());
        std::string       scope_spec;
        if (chain.has_root() && !context.env().git_root.empty()) {
            scope_spec = chain.root().lexically_relative(context.env().git_root).generic_string();
            if (scope_spec == ".") {
                scope_spec.clear();
            }
        }
        file_filter filter = chain;
        if (!scope_spec.empty()) {
            std::array<std::string_view, 1> const scope_patterns{scope_spec};
            filter = filter.with(scope_patterns, {});
        }
        filter = filter.with(opts.only, opts.exclude);

        // Prompt-only: emit just the instructions, skip git/context entirely.
        if (opts.prompt_only) {
            if (opts.apply || opts.apply_all) {
                throw soft_error{"prompt commit: --prompt-only cannot be combined with +apply.\n"};
            }
            std::string output;
            output += "Write a clear, descriptive Git commit message for the current changes.\n";
            output += commit_instructions();
            co_yield output;
            co_return;
        }

        if (!git::is_inside_worktree()) [[unlikely]] {
            throw soft_error{"prompt commit: Error: Not inside a git repository.\n"};
        }

        bool const applying = opts.apply || opts.apply_all;

        std::string diff_type = "staged changes";
        std::string diff      = git::diff(".", {.target = git::diff_target::cached});
        bool const  staged    = !diff.empty();

        if (!staged) {
            git::diff_request request{
              .target                 = git::diff_target::workdir,
              .include_untracked      = true,
              .show_untracked_content = true,
            };
            if (applying && !opts.apply_all) {
                // +apply commits tracked edits/deletions only, so the diff the
                // model sees must not mention untracked files it will not commit.
                request.include_untracked      = false;
                request.show_untracked_content = false;
                diff_type                      = "unstaged changes";
            } else {
                diff_type = "unstaged and untracked changes";
            }
            diff = git::diff(".", request);
        }

        if (filter.has_patterns()) {
            auto const before = git::diff_paths(diff);
            diff              = filter.filter_diff(diff);
            // The commit step works on the index, so a filtered view cannot
            // exclude already-staged files from the commit. Refuse rather than
            // commit files the model never saw.
            if (applying && staged && git::diff_paths(diff) != before) {
                throw soft_error{
                  "prompt commit: +apply cannot combine --only/--exclude (or a chain-wide file filter) "
                  "with already-staged changes; unstage the other files or commit the index with +apply alone.\n"};
            }
        }

        if (diff.empty()) {
            if (applying && !staged && !opts.apply_all) {
                throw soft_error{
                  "prompt commit: No tracked changes found. Use +apply-all to include untracked files.\n"};
            }
            throw soft_error{"prompt commit: No changes found in the repository.\n"};
        }

        // The commit itself happens after the chain has produced a message (see
        // the dispatcher's post-chain step). Publish what to stage and how.
        if (applying) {
            if (staged) {
                // Explicit staging wins: commit the index exactly as it is.
                context.published().set(fact_keys::commit_apply, "index");
            } else {
                context.published().set(fact_keys::commit_apply, opts.apply_all ? "all" : "tracked");
                std::string paths;
                for (auto const& path : git::diff_paths(diff)) {
                    paths += path;
                    paths.push_back('\n');
                }
                context.published().set(fact_keys::commit_paths, paths);
            }
        }

        auto const trimmed_diff  = trim_context_nl(diff, head_lines);
        auto const numbered_diff = git::add_line_numbers_to_diff(trimmed_diff);

        std::string output;
        output += std::format("Write a clear, descriptive Git commit message for the following {}.\n", diff_type);
        output += commit_instructions();
        output += "```diff\n";
        output += numbered_diff;
        if (output.back() != '\n') {
            output.push_back('\n');
        }
        output += "```\n ";

        co_yield output;
    }

    // The post-chain half of `+apply`: `execute_commit` only published what to
    // stage, because the message comes from a later AI sink. The dispatcher runs
    // this once the chain has finished, with the final facts.
    static void finalize_commit(finalize_view const& v) {
        auto const mode = known_of(v).get(fact_keys::commit_apply);
        if (!mode) {
            return; // `.commit` without +apply: nothing deferred
        }

        // Models often wrap the message in a Markdown fence; commit the block
        // body, not the fence. The message is the AI's plain answer, never the
        // accumulated context (so --with-context cannot leak the diff into it).
        auto const answer  = known_of(v).get(fact_keys::ai_answer);
        auto const message = answer ? text::extract_fenced_block(*answer) : std::string{};
        if (message.empty()) {
            if (!answer) {
                throw soft_error{"prompt commit: +apply needs an AI sink after .commit to write the message\n"};
            }
            throw soft_error{"prompt commit: +apply needs an AI answer to use as the commit message\n"};
        }

        try {
            if (*mode != "index") {
                std::vector<std::string> paths;
                if (auto const encoded = known_of(v).get(fact_keys::commit_paths)) {
                    paths = text::split_lines(*encoded);
                }
                git::stage(".", paths, *mode == "all");
            }
            git::commit(".", message);
        } catch (std::exception const& error) {
            throw soft_error{std::format("prompt commit: {}\n", error.what())};
        }
    }

    constexpr std::string_view help_commit =
      R"HELP(Usage: prompt commit [--head N] [--exclude GLOB]... [--only GLOB]... [FILE...] [--prompt-only] [+apply | +apply-all]

Asks the AI to write a Git commit message based on current changes.
It prioritizes staged changes (git diff --cached). If no changes are staged,
it evaluates all unstaged and untracked changes.

Options:
  --head N       Keep only the first N lines of the embedded context
  --exclude GLOB Skip files matching GLOB (repeatable; matched against path and basename)
  --only GLOB    Show only files matching GLOB (repeatable; alias: --file)
  FILE           Shorthand for --only FILE; a directory selects its subtree
  --prompt-only  Emit only the prompt text, without any diff context
  +apply         After the AI writes the message, commit the changes. Stages tracked
                 edits/deletions only; if something is already staged, commits that
                 index unchanged. Untracked files are left alone.
  +apply-all     Like +apply, but also stages untracked (new) files when nothing is
                 already staged.

The chain-wide `.files.only` / `.files.exclude` / `.files.scope` filters apply
as well, and shell completion offers only changed files.
)HELP";

    DANA_TOOL({
      .name             = "commit",
      .summary          = "Asks the AI to write a Git commit message based on current changes. It prioritizes staged "
                          "changes (git diff --cached). If no changes are staged, it evaluates all unstaged and untracked "
                          "changes. With +apply it also commits the changes after the AI writes the message.",
      .render_help_fn   = help_commit | dana::as_help,
      .step_fn          = &execute_commit,
      .complete_fn      = &completion::write_changed_file_values,
      .finalize         = &finalize_commit,
      .title_fn         = &commit_title,
      .files            = file_effect::none,
      .files_completion = file_completion::changed,
      .category         = dana::tool_category::git,
    });

} // namespace dana
