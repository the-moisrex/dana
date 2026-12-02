#include "../core/git.hpp"
#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/prompt_registry.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana {

    namespace {

        struct verify_options {
            std::vector<std::string> exclude;
            std::vector<std::string> only;
            bool                     prompt_only = false;
        };

        struct parsed_verify_args {
            verify_options                opts;
            std::vector<std::string_view> forward; // args still destined for git-dirty
        };

        parsed_verify_args parse_verify_args(text::string_views args) {
            parsed_verify_args result;
            for (std::size_t i = 0; i < args.size(); ++i) {
                std::string_view a          = args[i];
                auto const       take_value = [&](std::string_view flag) -> std::optional<std::string_view> {
                    if (a == flag) {
                        if (i + 1 >= args.size()) {
                            throw soft_error{std::format("prompt verify: option '{}' requires a value.\n", flag)};
                        }
                        return std::string_view{args[++i]};
                    }
                    if (a.size() > flag.size() && a.starts_with(flag) && a[flag.size()] == '=') {
                        return a.substr(flag.size() + 1);
                    }
                    return std::nullopt;
                };
                if (auto x = take_value("--exclude")) {
                    result.opts.exclude.emplace_back(*x);
                    continue;
                }
                if (auto x = take_value("--only")) {
                    result.opts.only.emplace_back(*x);
                    continue;
                }
                if (a == "--prompt-only") {
                    result.opts.prompt_only = true;
                    continue;
                }
                if (a.size() > 1 && a.front() == '-') {
                    result.forward.push_back(args[i]);
                    continue;
                }
                // A bare path is shorthand for --only, so `.verify src` restricts the
                // context to that file or directory.
                result.opts.only.emplace_back(a);
            }
            return result;
        }

        std::string_view verify_instructions() {
            return R"PROMPT(You are verifying uncommitted changes in a Git repository.
Your job is to validate correctness: check that the changes do
what they claim, handle edge cases, preserve invariants, and
introduce no bugs or regressions.

For each issue found:
  1. State whether the change is CORRECT or INCORRECT.
  2. If incorrect, identify the file and line, explain the failure,
     and provide a git diff that includes accurate hunk line numbers
     (e.g., @@ -start,count +start,count @@) to fix it.

If all changes are correct, state that clearly.

Unified diffs are provided without added line-number annotations.
Use their hunk headers to determine old-file and new-file coordinates:
  - Context lines advance both coordinates.
  - Deleted lines advance only the old-file coordinate.
  - Added lines advance only the new-file coordinate.
  - No-newline markers advance neither coordinate.
An omitted hunk count means one line.

If a file block is explicitly presented with line-number labels,
those labels identify lines in that displayed snapshot; they are
not source content. Do not copy them into proposed patches.
Do not assume working-tree file coordinates match a staged diff's
destination when additional unstaged edits exist.

Use the context actually provided. If it is truncated or lacks the
source needed for an accurate patch, explain that limitation rather
than inventing missing source or hunk coordinates.

)PROMPT";
        }

    } // namespace

    static void execute_verify(view const& v, result& r) {
        auto const head_lines = head_lines_or_throw(v);
        auto       pos_args   = positional_args(v);
        // positional_args drops --no-dedup; verify forwards it to git-dirty so the
        // escape hatch reaches the prompt that actually emits the files.
        if (std::ranges::any_of(v.args,
                                [](std::string_view const arg) {
                                    return arg == kNoDedupFlag;
                                }))
        {
            pos_args.emplace_back(kNoDedupFlag);
        }
        auto        parsed = parse_verify_args(pos_args);
        auto const& opts   = parsed.opts;

        // The chain-wide filter: its exclusions and includes join the explicit
        // ones, and a scope becomes an extra AND group. git-dirty inherits the
        // chain facts itself, so the forwarded arguments only need the flags
        // given to `.verify`.
        file_filter const chain = file_filter::from(v.prior, v.env);
        std::string       scope_spec;
        if (chain.has_root() && !v.env.git_root.empty()) {
            scope_spec = chain.root().lexically_relative(v.env.git_root).generic_string();
            if (scope_spec == ".") {
                scope_spec.clear();
            }
        }
        file_filter filter = chain;
        if (!scope_spec.empty()) {
            std::array<std::string_view, 1> const scope_patterns{scope_spec};
            filter = filter.with(scope_patterns, {});
        }
        filter = filter.with(parsed.opts.only, parsed.opts.exclude);

        // Prompt-only: emit just the instructions, skip git/context entirely.
        if (opts.prompt_only) {
            std::string output{verify_instructions()};
            r.out = std::move(output);
            return;
        }

        // Piped stdin wins; otherwise run git-dirty with the forwarded arguments.
        // Preserve context formatting: file rendering belongs to git-dirty, and
        // unified diffs already carry line coordinates in their hunk headers.
        //
        // A non-TTY harness (CI, an agent shell) attaches an empty pipe, so
        // `piped()` alone is not enough: only non-empty piped input replaces the
        // git-dirty context. Otherwise `.verify` would silently verify nothing.
        std::string context;
        bool const  piped = v.in.piped() && !v.in.text().empty();
        if (piped) {
            context = v.in.text();
        } else {
            std::vector<std::string_view> args;
            args.reserve(parsed.forward.size() + parsed.opts.only.size() + parsed.opts.exclude.size() + 2);
            bool has_output_mode = false;
            for (auto const& arg : parsed.forward) {
                if (arg == "--files" || arg == "-l" || arg == "--diff" || arg == "-d" || arg == "--full" ||
                    arg == "-f" || arg == "--full-diff" || arg == "-F")
                {
                    has_output_mode = true;
                }
                args.emplace_back(arg);
            }
            for (auto const& pattern : parsed.opts.only) {
                args.emplace_back("--only");
                args.emplace_back(pattern);
            }
            for (auto const& pattern : parsed.opts.exclude) {
                args.emplace_back("--exclude");
                args.emplace_back(pattern);
            }
            if (!has_output_mode) {
                args.emplace_back("--full-diff");
            }

            auto sub    = run_sub_prompt(v, "git-dirty", args);
            r.published = std::move(sub.published);

            // Remove trailing line endings without copying the entire context.
            while (!sub.out.empty() && (sub.out.back() == '\n' || sub.out.back() == '\r')) {
                sub.out.pop_back();
            }

            if (sub.out.empty()) {
                throw soft_error{"No changes found in the repository. Nothing to verify.\n"};
            }

            context = std::move(sub.out);
        }

        // Piped input is filtered here; git-dirty already applied the same filter.
        if (piped && filter.has_patterns()) {
            context = filter.filter_diff(context);
            if (context.empty()) {
                throw soft_error{"No changes left after applying --exclude/--only filters.\n"};
            }
        }

        std::string output{verify_instructions()};
        output += trim_context_nl(context, head_lines);
        if (!output.ends_with('\n')) {
            output.push_back('\n');
        }

        r.out = std::move(output);
    }

    static void render_help_verify(std::ostream& os) {
        os
          << R"EOF(Usage: prompt verify [--head N] [--exclude GLOB]... [--only GLOB]... [FILE...] [--prompt-only] [GIT-DIRTY OPTIONS...]
       some-command | prompt verify [--head N] [--exclude GLOB]... [--only GLOB]... [FILE...] [--prompt-only]

Verify uncommitted changes in the current Git repository for correctness.

When stdin carries piped content, that content is used as the context
instead of git-dirty (e.g. from a clipboard, a saved diff, or the output
of `git show`). An empty pipe (as in CI or an agent shell) falls back to
git-dirty, which embeds the full diff context (files + diffs); the AI is
asked to validate correctness, catch bugs, regressions, and missing edge
cases.

All extra arguments are forwarded to git-dirty (e.g. --staged,
--uncommitted, --except, --diff, --full, --full-diff). Default mode is
--full-diff so the AI sees both the current file state and the diff
markers.

Context is embedded without adding line-number annotations. Unified
diff hunk headers provide old-file and new-file line coordinates.
File-block formatting is supplied by git-dirty or the piped input.

Options:
  --head N       Keep only the first N lines of each embedded context file
  --exclude GLOB Skip files matching GLOB (repeatable; matched against path and basename)
  --only GLOB    Show only files matching GLOB (repeatable)
  FILE           Shorthand for --only FILE; a directory selects its subtree
  --prompt-only  Emit only the prompt text, without any context
  --no-dedup     Re-emit a file an earlier prompt already embedded
  -h, --help     Show this help

The chain-wide `.files.only` / `.files.exclude` / `.files.scope` filters apply
as well, and shell completion offers only changed files.
)EOF";
    }

    DANA_PROMPT({
      .name             = "verify",
      .summary          = "Verify uncommitted changes in the current Git repository for correctness.",
      .execute_fn       = &execute_verify,
      .render_help_fn   = &render_help_verify,
      .complete_fn      = &completion::write_changed_file_values,
      .files            = file_effect::embeds,
      .files_completion = file_completion::changed,
    });

} // namespace dana
