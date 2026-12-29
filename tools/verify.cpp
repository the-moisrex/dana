#include "../core/git.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dana {

    namespace {

        struct verify_options {
            std::vector<std::string> exclude;
            std::vector<std::string> only;
            bool                     prompt_only = false;
            // `+all` ignores the files earlier `.files`/`.read`/`.symbol` steps emitted
            // and verifies every change in the repository.
            bool all                             = false;
            // `+file` keeps the whole-file selection but skips the symbol-range
            // filter, so a `.symbol` step verifies every change in the symbol's files.
            bool file                            = false;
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
                if (a == "+all") {
                    result.opts.all = true;
                    continue;
                }
                if (a == "+file") {
                    result.opts.file = true;
                    continue;
                }
                // Forwarded git-dirty options that take a value: keep the value with
                // the flag so it is not mistaken for a positional --only pattern.
                if (a == "--context" || a == "-U") {
                    result.forward.push_back(args[i]);
                    if (i + 1 < args.size()) {
                        result.forward.push_back(args[++i]);
                    }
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

        // The files earlier chain steps emitted: `keys::files` (full file prompts)
        // and `keys::symbol_files` (`.symbol`). Deduplicated, order preserved. Empty
        // when no step narrowed the context.
        std::vector<std::string> prior_scope_files(facts const& prior) {
            std::vector<std::string>        files;
            std::unordered_set<std::string> seen;
            auto const                      collect = [&](std::optional<std::string_view> const& value) {
                if (!value) {
                    return;
                }
                for (auto& path : text::split_lines(*value)) {
                    if (!path.empty() && seen.insert(path).second) {
                        files.push_back(std::move(path));
                    }
                }
            };
            collect(prior.get(fact_keys::files));
            collect(prior.get(fact_keys::symbol_files));
            return files;
        }

        struct [[nodiscard]] symbol_range {
            std::string path;
            std::size_t start = 0;
            std::size_t end   = 0;
        };

        // Parse `keys::symbol_ranges`: one `path<TAB>start<TAB>end` entry per line.
        std::vector<symbol_range> parse_symbol_ranges(facts const& prior) {
            std::vector<symbol_range> ranges;
            auto const                value = prior.get(fact_keys::symbol_ranges);
            if (!value) {
                return ranges;
            }
            auto const parse_number = [](std::string_view text, std::size_t& out) {
                auto const [ptr, ec] = std::from_chars(text.begin(), text.end(), out);
                return ec == std::errc{} && ptr == text.end();
            };
            for (auto const& line : text::split_lines(*value)) {
                auto const first = line.find('\t');
                if (first == std::string::npos) {
                    continue;
                }
                auto const second = line.find('\t', first + 1);
                if (second == std::string::npos) {
                    continue;
                }
                symbol_range range;
                range.path = line.substr(0, first);
                if (!parse_number(std::string_view(line).substr(first + 1, second - first - 1), range.start) ||
                    !parse_number(std::string_view(line).substr(second + 1), range.end))
                {
                    continue;
                }
                if (range.start != 0) {
                    range.end = std::max(range.end, range.start);
                    ranges.push_back(std::move(range));
                }
            }
            return ranges;
        }

        // `@@ -old,count +new,count @@` -> (new start, new count). A missing count
        // means one line.
        std::optional<std::pair<std::size_t, std::size_t>> parse_hunk_header(std::string_view line) {
            if (!line.starts_with("@@ ")) {
                return std::nullopt;
            }
            auto const plus = line.find(" +");
            if (plus == std::string_view::npos) {
                return std::nullopt;
            }
            std::size_t pos         = plus + 2;
            auto const  read_number = [&](std::size_t& value) {
                value    = 0;
                bool any = false;
                while (pos < line.size() && line[pos] >= '0' && line[pos] <= '9') {
                    value = value * 10 + static_cast<std::size_t>(line[pos] - '0');
                    ++pos;
                    any = true;
                }
                return any;
            };
            std::size_t start = 0;
            if (!read_number(start)) {
                return std::nullopt;
            }
            std::size_t count = 1;
            if (pos < line.size() && line[pos] == ',') {
                ++pos;
                if (!read_number(count)) {
                    return std::nullopt;
                }
            }
            return std::pair{start, count};
        }

        bool hunk_overlaps(std::size_t start, std::size_t count, symbol_range const& range) {
            if (count == 0) {
                // A pure deletion: `start` is the new-file line just before the
                // removed region, so the deletion touches `start + 1`. Treat it as
                // inside when either side is adjacent to the range.
                return start + 1 >= range.start && start <= range.end;
            }
            std::size_t const end = start + count - 1;
            return start <= range.end && end >= range.start;
        }

        std::string_view strip_diff_path(std::string_view path) {
            while (!path.empty() && (path.back() == '\r' || path.back() == ' ' || path.back() == '\t')) {
                path.remove_suffix(1);
            }
            if (path.size() >= 2 && path.front() == '"' && path.back() == '"') {
                path.remove_prefix(1);
                path.remove_suffix(1);
            }
            return path;
        }

        std::string diff_header_path(std::string_view line) {
            auto const b = line.rfind(" b/");
            if (b != std::string_view::npos) {
                return std::string(line.substr(b + 3));
            }
            auto const a = line.rfind(" a/");
            if (a != std::string_view::npos) {
                return std::string(line.substr(a + 3));
            }
            return {};
        }

        // Keep only the diff hunks that overlap a symbol range. A ranged file's
        // full-file block is dropped because `.symbol` already emitted that source;
        // keeping both would duplicate the symbol. Files without a range are kept
        // whole (`.files`/`.read` and `.symbol +file`).
        std::string filter_symbol_context(std::string_view context, std::vector<symbol_range> const& ranges) {
            auto const has_ranges = [&](std::string_view path) {
                return std::ranges::any_of(ranges, [&](symbol_range const& range) {
                    return range.path == path;
                });
            };
            auto const overlaps = [&](std::string_view path, std::size_t start, std::size_t count) {
                return std::ranges::any_of(ranges, [&](symbol_range const& range) {
                    return range.path == path && hunk_overlaps(start, count, range);
                });
            };

            std::string out;
            std::string file_header;
            std::string current_path;
            std::string pending_old;
            bool        in_diff             = false;
            bool        in_hunk             = false;
            bool        keep_hunk           = false;
            bool        file_header_emitted = false;

            bool        in_file_block    = false;
            bool        file_block_fence = false;
            bool        file_block_kept  = false;
            bool        file_block_skip  = false;
            std::string file_block_header;

            bool in_file_wrapper   = false;
            bool file_wrapper_kept = false;

            auto const flush_diff = [&] {
                if (!in_diff) {
                    return;
                }
                // A file with no symbol range (or no hunks, e.g. a binary) is kept
                // whole. A ranged file with no kept hunk is dropped.
                if (!file_header_emitted && !has_ranges(current_path)) {
                    out += file_header;
                }
                file_header.clear();
                current_path.clear();
                pending_old.clear();
                in_diff             = false;
                in_hunk             = false;
                keep_hunk           = false;
                file_header_emitted = false;
            };

            auto const flush_file_block = [&] {
                if (!in_file_block) {
                    return;
                }
                if (file_block_kept) {
                    out += "```\n";
                }
                in_file_block    = false;
                file_block_fence = false;
                file_block_kept  = false;
                file_block_skip  = false;
                file_block_header.clear();
            };

            std::size_t pos = 0;
            while (pos < context.size()) {
                auto const nl   = context.find('\n', pos);
                auto const line = context.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);
                pos             = (nl == std::string_view::npos) ? context.size() : nl + 1;

                if (line.starts_with("<file ") && line.ends_with('>')) {
                    std::string_view name;
                    if (auto const at = line.find("name=\""); at != std::string_view::npos) {
                        auto const begin = at + 6;
                        auto const end   = line.find('"', begin);
                        if (end != std::string_view::npos) {
                            name = line.substr(begin, end - begin);
                        }
                    }
                    flush_diff();
                    in_file_wrapper   = true;
                    file_wrapper_kept = name.empty() || !has_ranges(name);
                    if (file_wrapper_kept) {
                        out += line;
                        out.push_back('\n');
                    }
                    continue;
                }
                if (line == "</file>" && in_file_wrapper) {
                    flush_file_block();
                    if (file_wrapper_kept) {
                        out += line;
                        out.push_back('\n');
                    }
                    in_file_wrapper   = false;
                    file_wrapper_kept = false;
                    continue;
                }
                if (in_file_wrapper && !file_wrapper_kept) {
                    continue;
                }

                if (in_file_block) {
                    if (!file_block_fence) {
                        file_block_header += line;
                        file_block_header.push_back('\n');
                        if (line.starts_with("```")) {
                            file_block_fence = true;
                        }
                        continue;
                    }
                    if (line == "```") {
                        flush_file_block();
                        continue;
                    }
                    // A ranged file's source was already emitted by `.symbol`; keeping
                    // the full-file block would duplicate the symbol.
                    if (file_block_skip) {
                        continue;
                    }
                    if (!file_block_kept) {
                        out             += file_block_header;
                        file_block_kept  = true;
                    }
                    out += line;
                    out.push_back('\n');
                    continue;
                }

                if (line.starts_with("File: ")) {
                    auto const       suffix = line.rfind(" (");
                    std::string_view path   = line.substr(6);
                    if (suffix != std::string_view::npos && suffix > 6) {
                        path = line.substr(6, suffix - 6);
                    }
                    flush_diff();
                    in_file_block     = true;
                    file_block_fence  = false;
                    file_block_kept   = false;
                    file_block_skip   = has_ranges(path);
                    file_block_header = std::string(line);
                    file_block_header.push_back('\n');
                    continue;
                }

                if (line.starts_with("diff --git ")) {
                    flush_diff();
                    in_diff             = true;
                    in_hunk             = false;
                    keep_hunk           = false;
                    file_header_emitted = false;
                    file_header         = std::string(line);
                    file_header.push_back('\n');
                    current_path = diff_header_path(line);
                    pending_old.clear();
                    continue;
                }

                if (in_diff) {
                    if (line == "```") {
                        flush_diff();
                        out += line;
                        out.push_back('\n');
                        continue;
                    }
                    if (line.starts_with("@@ ")) {
                        auto const parsed = parse_hunk_header(line);
                        keep_hunk =
                          !parsed || !has_ranges(current_path) || overlaps(current_path, parsed->first, parsed->second);
                        if (keep_hunk && !file_header_emitted) {
                            out                 += file_header;
                            file_header_emitted  = true;
                        }
                        if (keep_hunk) {
                            out += line;
                            out.push_back('\n');
                        }
                        in_hunk = true;
                        continue;
                    }
                    if (!in_hunk) {
                        if (line.starts_with("--- ")) {
                            auto const old_path = strip_diff_path(line.substr(4));
                            if (old_path.starts_with("a/")) {
                                pending_old = old_path.substr(2);
                            }
                        } else if (line.starts_with("+++ ")) {
                            auto const new_path = strip_diff_path(line.substr(4));
                            if (new_path == "/dev/null") {
                                current_path = pending_old;
                            } else if (new_path.starts_with("b/")) {
                                current_path = new_path.substr(2);
                            }
                        }
                        file_header += line;
                        file_header.push_back('\n');
                        continue;
                    }
                    if (keep_hunk) {
                        out += line;
                        out.push_back('\n');
                    }
                    continue;
                }

                out += line;
                out.push_back('\n');
            }
            flush_diff();
            flush_file_block();
            return out;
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

        static node_task execute_verify() {
            auto const head_lines = head_lines_or_throw();
            auto       pos_args   = positional_args();
            // positional_args drops --no-dedup; verify forwards it to git-dirty so the
            // escape hatch reaches the prompt that actually emits the files.
            if (std::ranges::any_of(context.args(),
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
            filter = filter.with(parsed.opts.only, parsed.opts.exclude);

            // Earlier `.files`/`.read`/`.symbol` steps narrow the context unless `+all`.
            // This is another AND group, so explicit `--only`/FILE arguments intersect
            // with the earlier selection instead of replacing it.
            std::vector<std::string> const prior_files =
              opts.all ? std::vector<std::string>{} : prior_scope_files(context.prior());
            if (!prior_files.empty()) {
                filter = filter.with(prior_files, {});
            }

            // Prompt-only: emit just the instructions, skip git/context entirely.
            if (opts.prompt_only) {
                std::string const output{verify_instructions()};
                co_yield output;
                co_return;
            }

            // `.symbol` also publishes the source ranges it emitted. Unless `+all`/`+file`
            // (or an explicit full-file output mode) widened the scope, keep only the
            // diff hunks inside them. git-dirty is asked for zero-context hunks so
            // unrelated changes in the same file do not ride along in a shared hunk.
            bool const explicit_full = std::ranges::any_of(parsed.forward, [](std::string_view const arg) {
                return arg == "--full" || arg == "-f" || arg == "--full-diff" || arg == "-F";
            });
            std::vector<symbol_range> const ranges =
              (opts.all || opts.file || explicit_full)
                ? std::vector<symbol_range>{}
                : parse_symbol_ranges(context.prior());

            // Piped stdin wins; otherwise run git-dirty with the forwarded arguments.
            // Preserve context formatting: file rendering belongs to git-dirty, and
            // unified diffs already carry line coordinates in their hunk headers.
            //
            // A non-TTY harness (CI, an agent shell) attaches an empty pipe, so
            // `piped()` alone is not enough: only non-empty piped input replaces the
            // git-dirty context. Otherwise `.verify` would silently verify nothing.
            std::string diff_text;
            bool const  piped = context.input().piped() && !context.input().text().empty();

            // With nothing to verify, `.verify` contributes no block: the chain keeps
            // whatever earlier steps produced (a note, a file selection, a symbol) and
            // exits cleanly. A bare `.verify` (the first segment) has nothing to show
            // at all, so it errors instead of printing an empty template. The
            // `no_changes` fact lets an AI sink refuse the selector-only context a
            // `.files`/`.symbol` step would otherwise leave behind, so `.symbol X .verify
            // .ai.*` and `.files X .verify .chat.*` still fail.
            auto const no_changes = [&](std::string_view message) {
                if (context.index() == 0 && !piped) [[unlikely]] {
                    throw soft_error{std::string(message)};
                }
                context.diagnostic_buffer() = std::string(message);
                context.published().set(fact_keys::no_changes, "1");
            };

            if (piped) {
                diff_text = context.input().text();
            } else {
                std::vector<std::string_view> args;
                args.reserve(parsed.forward.size() + parsed.opts.only.size() + parsed.opts.exclude.size() + 4);
                bool has_output_mode = false;
                bool has_context     = false;
                for (auto const& arg : parsed.forward) {
                    if (arg == "--files" || arg == "-l" || arg == "--diff" || arg == "-d" || arg == "--full" ||
                        arg == "-f" || arg == "--full-diff" || arg == "-F")
                    {
                        has_output_mode = true;
                    }
                    if (arg == "--context" || arg == "-U") {
                        has_context = true;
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
                    // `.symbol` already supplied the symbol source, so the diff alone is
                    // enough; `--full-diff` would repeat the symbol's file block.
                    args.emplace_back(ranges.empty() ? "--full-diff" : "--diff");
                }
                if (!ranges.empty() && !has_context) {
                    args.emplace_back("--context");
                    args.emplace_back("0");
                }

                // git-dirty inherits the chain facts but not the prior emitted files
                // (`keys::files` is a dedup record, not an include filter). Pass the
                // scope as a separate include group so it ANDs with explicit --only.
                std::optional<facts> scope_facts;
                if (!prior_files.empty()) {
                    facts scoped;
                    scoped.set(fact_keys::included_files, chain.include_fact(prior_files));
                    scope_facts = std::move(scoped);
                }

                auto sub = run_sub_tool("git-dirty", args, std::nullopt, scope_facts ? &*scope_facts : nullptr);
                context.published() = std::move(sub.published());

                // Remove trailing line endings without copying the entire context.
                while (!sub.out().empty() && (sub.out().back() == '\n' || sub.out().back() == '\r')) {
                    sub.out().pop_back();
                }

                if (sub.out().empty()) [[unlikely]] {
                    no_changes("No changes found in the repository. Nothing to verify.\n");
                    co_return;
                }

                diff_text = std::move(sub.out());
            }

            // Piped input is filtered here; git-dirty already applied the same filter.
            if (piped && filter.has_patterns()) {
                diff_text = filter.filter_diff(diff_text);
                if (diff_text.empty()) [[unlikely]] {
                    no_changes("No changes left after applying --exclude/--only filters.\n");
                    co_return;
                }
            }

            if (!ranges.empty()) {
                diff_text = filter_symbol_context(diff_text, ranges);
                if (diff_text.empty()) [[unlikely]] {
                    no_changes("No changes left after narrowing to the selected symbols.\n");
                    co_return;
                }
            }

            std::string output{verify_instructions()};
            output += trim_context_nl(diff_text, head_lines);
            if (!output.ends_with('\n')) {
                output.push_back('\n');
            }

            co_yield output;
        }

        std::string verify_title(tool_title_context const& ctx) {
            if (ctx.prior != nullptr) {
                if (auto const symbols = ctx.prior->get(fact_keys::symbol_names); symbols && !symbols->empty()) {
                    auto const names = text::split_lines(*symbols);
                    if (!names.empty() && !names.front().empty()) {
                        return "Verify " + names.front();
                    }
                }
            }
            auto const operand = first_title_operand(ctx.args, {"--only", "--exclude", "--head", "--context", "-U"});
            if (!operand.empty()) {
                return "Verify " + title_basename(operand);
            }
            return "Verify changes";
        }

        constexpr std::string_view help_verify =
          R"HELP(Usage: prompt verify [--head N] [+all] [+file] [--exclude GLOB]... [--only GLOB]... [FILE...] [--prompt-only] [GIT-DIRTY OPTIONS...]
       some-command | prompt verify [--head N] [+all] [+file] [--exclude GLOB]... [--only GLOB]... [FILE...] [--prompt-only]

Verify uncommitted changes in the current Git repository for correctness.

When stdin carries piped content, that content is used as the context
instead of git-dirty (e.g. from a clipboard, a saved diff, or the output
of `git show`). An empty pipe (as in CI or an agent shell) falls back to
git-dirty, which embeds the full diff context (files + diffs); the AI is
asked to validate correctness, catch bugs, regressions, and missing edge
cases.

When an earlier chain step embedded files (`.files`, `.read`, `.symbol`, ...),
verify narrows the change context to those files. The restriction is an
additional AND group, so explicit --only/FILE arguments intersect with it.
When the earlier step was `.symbol`, verify also keeps only the lines and diff
hunks inside the emitted symbols, so changes elsewhere in the same file are
excluded. Pass +file (or --full/--full-diff) to keep whole files but ignore
the symbol ranges, or +all to verify every change in the repository.

When there are no changes, a bare `.verify` errors (there is nothing to show);
after another step, verify emits no context (a note goes to stderr) and the
chain keeps whatever that step produced. An AI sink later in the chain refuses
to run instead of sending an empty or selector-only prompt, so `.verify .chat.*`
and `.symbol X .verify .ai.*` fail cleanly.

All extra arguments are forwarded to git-dirty (e.g. --staged,
--uncommitted, --except, --diff, --full, --full-diff). Default mode is
--full-diff so the AI sees both the current file state and the diff
markers; when `.symbol` already supplied the symbol source, the default is
--diff to avoid repeating it.

Context is embedded without adding line-number annotations. Unified
diff hunk headers provide old-file and new-file line coordinates.
File-block formatting is supplied by git-dirty or the piped input.

Options:
  +all           Ignore files selected by earlier chain steps; verify all changes
  +file          Keep the earlier file selection but ignore symbol ranges
  --head N       Keep only the first N lines of each embedded context file
  --exclude GLOB Skip files matching GLOB (repeatable; matched against path and basename)
  --only GLOB    Show only files matching GLOB (repeatable)
  FILE           Shorthand for --only FILE; a directory selects its subtree
  --prompt-only  Emit only the prompt text, without any context
  --no-dedup     Re-emit a file an earlier prompt already embedded
  -h, --help     Show this help

The chain-wide `.files.only` / `.files.exclude` / `.files.scope` filters apply
as well, and shell completion offers only changed files.
)HELP";
    } // namespace

    DANA_TOOL({
      .name             = "verify",
      .summary          = "Verify uncommitted changes in the current Git repository for correctness.",
      .render_help_fn   = help_verify | dana::as_help,
      .step_fn          = &execute_verify,
      .complete_fn      = &completion::write_changed_file_values,
      .title_fn         = &verify_title,
      .files            = file_effect::embeds,
      .files_completion = file_completion::changed,
      .category         = dana::tool_category::git,
    });

} // namespace dana
