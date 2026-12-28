#include "../core/fs.hpp"
#include "../core/git.hpp"
#include "../core/process.hpp"
#include "../cpp/source.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/catalog_context.hpp"
#include "../runtime/diagnostics.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/file_scope.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_exec.hpp"
#include "../runtime/tool_hooks.hpp"
#include "../runtime/tool_registry.hpp"
#include "core/strings.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace dana {

    namespace {

        using dana::text::strip_trailing_newlines;

        std::string git_toplevel() {
            try {
                return git::toplevel();
            } catch (...) {
                return {};
            }
        }

        // The `+flags` this prompt understands. Anything else stays a file argument,
        // so a stray `+something` still reaches clang-tidy the way it always did.
        struct tidy_mode {
            bool config     = false; // also embed the `.clang-tidy` files
            bool headers    = false; // keep included-header diagnostics
            bool fix        = false; // apply auto-fixes
            bool fix_errors = false; // --fix-errors (implies fix)
            bool fix_dry    = false; // report fix-its without writing
            bool worklist   = false; // numbered per-file worklist
            bool suppress   = false; // NOLINT placement suggestions
        };

        bool consume_mode_flag(std::string_view const arg, tidy_mode& mode) {
            if (arg == "+config") {
                mode.config = true;
                return true;
            }
            if (arg == "+headers") {
                mode.headers = true;
                return true;
            }
            if (arg == "+fix") {
                mode.fix = true;
                return true;
            }
            if (arg == "+fix-errors") {
                mode.fix        = true;
                mode.fix_errors = true;
                return true;
            }
            if (arg == "+fix-dry") {
                mode.fix     = true;
                mode.fix_dry = true;
                return true;
            }
            if (arg == "+worklist") {
                mode.worklist = true;
                return true;
            }
            if (arg == "+suppress") {
                mode.suppress = true;
                return true;
            }
            return false;
        }

        std::vector<std::string_view> without_mode_flags(text::string_views args, tidy_mode& mode) {
            std::vector<std::string_view> out;
            out.reserve(args.size());
            for (std::string_view const arg : args) {
                if (!consume_mode_flag(arg, mode)) {
                    out.push_back(arg);
                }
            }
            return out;
        }

        std::string mode_flags_to_string(tidy_mode const& mode) {
            std::string out;
            auto const  add = [&](bool is_on, std::string_view flag) {
                if (is_on) {
                    out += ' ';
                    out += flag;
                }
            };
            add(mode.config, "+config");
            add(mode.headers, "+headers");
            add(mode.fix, "+fix");
            add(mode.fix_errors, "+fix-errors");
            add(mode.fix_dry, "+fix-dry");
            add(mode.worklist, "+worklist");
            add(mode.suppress, "+suppress");
            return out;
        }

        // A per-invocation path under the temp directory for `--export-fixes`.
        std::filesystem::path temp_fixes_path() {
            static std::atomic<std::uint64_t> counter{0};
            auto const                        stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            auto const                        num   = counter.fetch_add(1);
            return std::filesystem::temp_directory_path() /
                   ("dana-clang-tidy-" + std::to_string(stamp) + "-" + std::to_string(num) + ".yaml");
        }

        // Count the `DiagnosticName:` entries in a clang-tidy `--export-fixes` file.
        std::size_t count_fix_its(std::filesystem::path const& path) {
            std::ifstream file(path);
            if (!file) {
                return 0;
            }
            std::size_t count = 0;
            std::string line;
            while (std::getline(file, line)) {
                if (line.contains("DiagnosticName:")) {
                    ++count;
                }
            }
            return count;
        }

        std::string git_diff_for(std::vector<std::string> const& paths) {
            try {
                git::diff_request request;
                request.target                 = git::diff_target::workdir;
                request.pathspec               = paths;
                request.include_untracked      = true;
                request.show_untracked_content = true;
                return strip_trailing_newlines(git::diff(".", request));
            } catch (...) {
                return {};
            }
        }

        // The tracked files with working-tree changes, as git names them.
        std::vector<std::string> git_changed_names() {
            std::vector<std::string> names;
            try {
                auto const  text = git::diff(".", {.target = git::diff_target::workdir, .name_only = true});
                std::size_t pos  = 0;
                while (pos < text.size()) {
                    auto const newline = text.find('\n', pos);
                    auto const end     = newline == std::string::npos ? text.size() : newline;
                    if (end > pos) {
                        names.push_back(text.substr(pos, end - pos));
                    }
                    if (newline == std::string::npos) {
                        break;
                    }
                    pos = newline + 1;
                }
            } catch (...) { // NOLINT(bugprone-empty-catch)
            }
            return names;
        }

        // Every `.clang-tidy` file in the repository (tracked or untracked), sorted.
        // Without a repository the current tree is walked instead, skipping hidden
        // directories the way the file prompts do.
        std::vector<std::filesystem::path> find_clang_tidy_configs(std::string const& git_root) {
            namespace fs = std::filesystem;

            std::error_code error;
            auto const      base = git_root.empty() ? fs::current_path(error) : fs::path(git_root);
            if (base.empty()) {
                return {};
            }

            std::vector<std::string> files;
            try {
                files = git::all_files(base.string());
            } catch (...) {
                files.clear();
            }

            std::vector<fs::path> configs;
            if (!files.empty()) {
                for (auto const& relative : files) {
                    fs::path const path{relative};
                    if (path.filename() == ".clang-tidy") {
                        configs.push_back(base / path);
                    }
                }
            } else {
                fs::recursive_directory_iterator iterator(base, fs::directory_options::skip_permission_denied, error);
                fs::recursive_directory_iterator const end;
                while (!error && iterator != end) {
                    auto const& path = iterator->path();
                    if (iterator->is_directory(error) && path.filename().string().starts_with('.')) {
                        iterator.disable_recursion_pending();
                    } else if (!error && iterator->is_regular_file(error) && path.filename() == ".clang-tidy") {
                        configs.push_back(path);
                    }
                    iterator.increment(error);
                }
            }

            std::ranges::sort(configs);
            configs.erase(std::ranges::unique(configs).begin(), configs.end());
            return configs;
        }

        // `clang-tidy`/`nolint` only make sense in a clang-tidy session. The
        // session publishes `tool_extra` (and the legacy marker); either is
        // enough. Availability never authorizes: a direct call still goes
        // through policy.
        bool tidy_tool_available(catalog_context const& ctx) {
            if (ctx.prior == nullptr) {
                return false;
            }
            return ctx.prior->get(fact_keys::clang_tidy).has_value() || tool_extra_contains(ctx, "clang-tidy") ||
                   tool_extra_contains(ctx, "nolint");
        }

    } // namespace

    namespace {
        bool tidy_input_flag(nlohmann::json const& input, std::string_view key) {
            auto const entry = input.find(std::string(key));
            return entry != input.end() && entry->is_boolean() && entry->get<bool>();
        }

        access clang_tidy_required_for_call(tool_call::call const& call) {
            bool const fix     = tidy_input_flag(call.input, "fix") || tidy_input_flag(call.input, "fix-errors");
            bool const fix_dry = tidy_input_flag(call.input, "fix-dry");
            return fix && !fix_dry ? access::write : access::none;
        }
    } // namespace

    static node_task execute_clang_tidy() {
        namespace fs    = std::filesystem;
        auto head_lines = head_lines_or_throw();

        tidy_mode  mode;
        auto const args      = without_mode_flags(context.args(), mode);
        auto const file_args = positional_args(args);

        if (mode.fix && !mode.fix_dry && !covers(context.granted(), access::write)) {
            context.diagnostic_buffer() = "clang-tidy: +fix requires write capability\n";
            co_return;
        }

        std::string git_root = git_toplevel();

        // clang-tidy.sh runs on "${ARGS[@]}" (parse_arguments strips --head) but
        // displays "$*" — the MAIN positional params, which parse_arguments never
        // touches (a bash function's `set --`/`shift` is local). So `$*` keeps
        // --head verbatim. The `if [ $# -eq 0 ]` guard tests the raw arg count.
        file_filter const        filter = file_filter::from(context.prior(), context.env());
        std::vector<std::string> run_args;     // ARGS
        std::vector<std::string> display_args; // $*
        if (!file_args.empty()) {
            for (std::string_view const arg : args) {
                display_args.emplace_back(arg);
            }
            // A bare basename (`.clang-tidy input.cpp`) is resolved the same way
            // `.read` resolves it: exact path first, then a repository-wide
            // fuzzy match. Without this, clang-tidy would be handed a path that
            // does not exist relative to the cwd and report nothing.
            run_args.reserve(file_args.size());
            for (auto const& arg : file_args) {
                std::error_code ec;
                if (fs::exists(arg, ec)) {
                    run_args.push_back(arg);
                    continue;
                }
                if (auto const resolved = filter.resolve(context.env(), arg)) {
                    std::error_code rel_ec;
                    auto const      relative = fs::relative(*resolved, fs::current_path(), rel_ec);
                    run_args.push_back(rel_ec ? resolved->string() : relative.string());
                } else {
                    run_args.push_back(arg);
                }
            }
        } else {
            // No FILE arguments: reuse the files the chain already mentioned
            // (`.read a.cpp b.hpp .clang-tidy`), so they need not be repeated.
            file_scope const scope(context.prior());
            auto const&      chain_files = scope.files();
            if (!chain_files.empty()) {
                for (auto const& path : chain_files) {
                    run_args.push_back(path);
                    display_args.push_back(display_path(context.env(), path));
                }
            } else {
                auto const selected =
                  filter.empty() ? select_files(context.env()) : select_files(context.env(), filter);
                if (selected.empty()) {
                    context.diagnostic_buffer() = "No files specified or selected.\n";
                    co_return;
                }
                for (auto const& selected_path : selected) {
                    run_args.push_back(selected_path.string());
                    display_args.emplace_back(selected_path.string());
                }
            }
        }

        // The chain-wide filter drops a file from both the run and the display.
        if (filter.has_patterns()) {
            std::erase_if(run_args, [&](std::string_view arg_item) {
                return !filter.selected(arg_item);
            });
            std::erase_if(display_args, [&](std::string_view arg_item) {
                return !filter.selected(arg_item);
            });
            if (run_args.empty() && display_args.empty()) {
                context.diagnostic_buffer() = "No files left after the chain's file filter.\n";
                co_return;
            }
        }

        // find_build_dir: scan $PWD then the git root for a compile_commands.json.
        std::string build_dir;
        {
            std::vector<std::string> bases;
            bases.emplace_back(".");
            if (!git_root.empty()) {
                bases.push_back(git_root);
            }
            static constexpr std::array<char const*, 10> common_dirs = {
              "build",
              "build-dev",
              "build-dev-clang",
              "build-dev-gcc",
              "cmake-build-debug",
              "cmake-build-release",
              "out",
              "build/Debug",
              "build/Release",
              ".",
            };
            for (auto const& base : bases) {
                std::string found;
                for (char const* dir : common_dirs) {
                    auto const      check = fs::path(base) / dir / "compile_commands.json";
                    std::error_code ec;
                    if (fs::is_regular_file(check, ec)) {
                        found = fs::canonical(fs::path(base) / dir);
                        break;
                    }
                }
                if (!found.empty()) {
                    build_dir = found;
                    break;
                }
            }
        }

        std::vector<std::string> ct_args;
        ct_args.emplace_back("--quiet");
        if (!build_dir.empty()) {
            ct_args.emplace_back("-p");
            ct_args.push_back(build_dir);
        }

        std::string command_str = "clang-tidy";
        for (auto const& a : ct_args) {
            command_str += ' ';
            command_str += a;
        }
        command_str += mode_flags_to_string(mode);
        for (auto const& a : display_args) {
            command_str += ' ';
            command_str += a;
        }

        // clang-tidy "${CT_ARGS[@]}" "${ARGS[@]}" 2>&1 || true
        auto const run_tidy = [&](std::vector<std::string> const& extra) {
            std::vector<std::string> storage = {"bash", "-c", "clang-tidy \"$@\" 2>&1", "clang-tidy"};
            for (auto const& a : extra) {
                storage.push_back(a);
            }
            for (auto const& a : ct_args) {
                storage.push_back(a);
            }
            for (auto const& a : run_args) {
                storage.push_back(a);
            }
            return dana::process::run_command(storage);
        };

        // The fix pass is deterministic: apply (or preview) the auto-fixable checks
        // before the model ever sees the diagnostics, then report only what is left.
        // `--header-filter=^$` is load-bearing: without it clang-tidy also rewrites
        // the headers included by the target, and some of its header fixes (e.g.
        // making a `string_views` constructor `explicit`) break the build.
        std::string fix_report;
        std::string run_output;
        if (mode.fix) {
            auto const before = mode.fix_dry ? std::vector<std::string>{} : git_changed_names();
            if (mode.fix_dry) {
                auto const                     fixes = temp_fixes_path();
                std::vector<std::string> const flags{
                  "--header-filter=^$",
                  static_cast<std::string>("--export-fixes=") + fixes.string(),
                };
                auto const        preview = run_tidy(flags);
                std::size_t const count   = count_fix_its(fixes);
                std::error_code   ec;
                fs::remove(fixes, ec);
                fix_report = "[dry-run] " + std::to_string(count) +
                             " fix-it set(s) are available; the files were not modified.\n\n";
                run_output = preview.stdout_data;
            } else {
                std::vector<std::string> flags{"--header-filter=^$", "--fix"};
                if (mode.fix_errors) {
                    flags.emplace_back("--fix-errors");
                }
                (void) run_tidy(flags); // the fixes are applied; the report comes from the re-run below

                // If anything outside the target set moved, say so instead of
                // pretending only the target changed.
                auto const  after = git_changed_names();
                std::string strays;
                for (auto const& name : after) {
                    if (
                      std::ranges::find(before, name) == before.end() && !diagnostics::matches_targets(name, run_args))
                    {
                        strays += "  " + name + "\n";
                    }
                }
                if (!strays.empty()) {
                    fix_report = "Warning: clang-tidy also modified files outside the target set:\n" + strays + "\n";
                }

                std::string const diff = git_diff_for(run_args);
                if (!diff.empty()) {
                    fix_report += "clang-tidy applied these fixes:\n\n```diff\n" + diff + "\n```\n\n";
                }
                // Line numbers moved, so the remainder must come from a fresh,
                // read-only pass.
                run_output = run_tidy({}).stdout_data;
            }
        } else {
            run_output = run_tidy({}).stdout_data;
        }

        std::string output;
        if (mode.config) {
            auto const configs = find_clang_tidy_configs(git_root);
            if (!configs.empty()) {
                output += "The following `.clang-tidy` configuration files apply to this tree:\n\n";
                std::optional<std::filesystem::path> const root =
                  git_root.empty() ? std::nullopt : std::optional<std::filesystem::path>(git_root);
                for (auto const& config : configs) {
                    auto const label  = dana::fs::relative_path(config, root).generic_string();
                    output           += embed_file(config, label, {}, context.api_mode());
                }
            }
        }

        auto const parsed = diagnostics::parse(run_output);
        auto const kept =
          mode.headers ? parsed.diagnostics : diagnostics::filter_to_targets(parsed.diagnostics, run_args);

        std::string preamble;
        if (mode.headers) {
            preamble = "Review the following `" + command_str +
                       "` output and fix the issues it reports. Warnings in included headers are context; only the "
                       "files named in the command are targets.\n";
        } else {
            preamble = "Review the following `" + command_str +
                       "` output and fix the issues it reports. Only diagnostics for the named target file(s) are "
                       "shown; pass +headers to include every header.\n";
        }

        if (mode.fix) {
            preamble += fix_report;
        }

        if (!mode.worklist && !mode.suppress) {
            std::string const summary = diagnostics::summarize(kept);
            if (!summary.empty()) {
                preamble += "\nDiagnostics at a glance:\n";
                preamble += summary;
            }
        }

        std::string body;
        if (mode.worklist) {
            body = strip_trailing_newlines(diagnostics::to_worklist(kept));
        } else if (mode.suppress) {
            body = strip_trailing_newlines(diagnostics::to_suppressions(kept));
        } else {
            body = strip_trailing_newlines(diagnostics::to_text(kept));
        }
        // `head -n 0` prints nothing (unlike a sed range), and the inner $(...)
        // re-strips trailing newlines, so a trailing blank line is dropped.
        if (head_lines) {
            body = strip_trailing_newlines(head_output(body, *head_lines));
        }

        output += preamble;
        output += '\n';
        if (kept.empty()) {
            output += "No diagnostics for the target file(s).\n";
        } else {
            output += "```text\n";
            output += body;
            output += "\n```\n";
        }

        // A clang-tidy session marker plus the baseline the `.ai.loop` agent loop
        // diffs against when it re-checks edited files. Published even with no
        // diagnostics, so the loop still knows this is a clang-tidy session.
        context.published().set(fact_keys::clang_tidy, "1");
        context.published().set(fact_keys::clang_tidy_baseline, diagnostics::to_text(kept));
        // The catalog reads this rather than a hard-coded session check: a
        // clang-tidy session advertises the `clang-tidy`/`nolint` tools.
        context.published().set(fact_keys::tool_extra, "clang-tidy\nnolint");

        co_yield output;
    }

    constexpr std::string_view help_clang_tidy = R"HELP(Usage: prompt clang-tidy [--head N] [+flags] [FILE...]
       some-command | prompt clang-tidy [--head N] [+flags] [FILE...]

Runs `clang-tidy` on the provided files and outputs a prompt to fix the identified issues.
If no files are provided, the files already mentioned earlier in the chain (for example by
`.read`) are used; otherwise `fzf -m` is used to choose them interactively.

Only diagnostics for the named target files are shown by default, so warnings from
included headers do not drown the signal; a per-file/per-check summary is added at the top.

Options:
  +config       Also embed the `.clang-tidy` configuration files in the context
  +headers      Keep diagnostics from included headers too (the old, unfiltered output)
  +fix          Apply clang-tidy's auto-fixes first, show the diff, then report the remainder
  +fix-errors   Like +fix, but also apply fixes when compilation errors are present
  +fix-dry      Report how many fix-it sets are available without writing any file
  +worklist     Emit a numbered `line:col check` worklist per file instead of raw output
  +suppress     Emit ready-to-paste NOLINT suppressions per file
  --head N      Keep only the first N lines of the reported output
  -h, --help    Show this help
)HELP";

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    namespace {
        std::string clang_tidy_guidance(catalog_context const& ctx) {
            if (ctx.prior == nullptr || !ctx.prior->get(fact_keys::clang_tidy)) {
                return {};
            }
            return "- This is a clang-tidy session: the `clang-tidy` tool re-runs the checks on the\n"
                   "  files you name, and edited files are re-checked automatically after each\n"
                   "  edit (only what changed is reported). Use the `nolint` tool to suppress a\n"
                   "  check on a line instead of hand-editing the line.\n";
        }

        struct tidy_state {
            bool                                 initialized = false;
            bool                                 active      = false;
            std::vector<diagnostics::diagnostic> baseline;
        };

        std::string clang_tidy_recheck(std::vector<std::string> const&       files,
                                       std::vector<diagnostics::diagnostic>& baseline) {
            text::string_views const args(files);
            std::string              output;
            try {
                output = run_sub_tool("clang-tidy", args, std::nullopt, nullptr, false).out();
            } catch (std::exception const& failure) {
                return "### Tool: clang-tidy (recheck)\nclang-tidy could not run: " + std::string(failure.what()) +
                       "\n";
            }
            if (output.contains("command not found") || output.contains("Error while processing")) {
                return {};
            }

            auto const parsed = diagnostics::parse(output);
            auto const now    = diagnostics::filter_to_targets(parsed.diagnostics, files);
            auto const before = diagnostics::filter_to_targets(baseline, files);
            auto const change = diagnostics::diff(before, now);

            std::erase_if(baseline, [&](diagnostics::diagnostic const& d) {
                return diagnostics::matches_targets(d.path, files);
            });
            baseline.insert(baseline.end(), now.begin(), now.end());

            return "### Tool: clang-tidy (recheck)\n" + diagnostics::format_change(change);
        }

        // Re-check edited C++ sources after a batch. The hook owns the whole
        // clang-tidy session behavior; the agent loop only sees a descriptor
        // with an `after_batch_fn` and `edits_files` metadata.
        void tidy_after_batch(tool_batch_result const& outcome, tool_hook_context const& ctx, tool_hook_output& out) {
            auto& state = hook_state<tidy_state>(ctx, "clang-tidy");
            if (!state.initialized) {
                state.initialized = true;
                state.active      = context.prior().get(fact_keys::clang_tidy).has_value();
                if (auto const blob = context.prior().get(fact_keys::clang_tidy_baseline)) {
                    state.baseline = diagnostics::parse(*blob).diagnostics;
                }
            }
            if (!state.active) {
                return;
            }
            std::vector<std::string> files;
            for (auto const& call : outcome.calls) {
                auto const* desc = find_tool(call.name);
                if (desc == nullptr || !desc->edits_files) {
                    continue;
                }
                std::string path;
                for (char const* key : {"path", "file"}) {
                    auto const it = call.input.find(key);
                    if (it != call.input.end() && it->is_string()) {
                        path = it->get<std::string>();
                        break;
                    }
                }
                if (!path.empty() && cpp_core::is_source_file(path) && std::ranges::find(files, path) == files.end()) {
                    files.push_back(path);
                }
            }
            if (files.empty()) {
                return;
            }
            auto const change = clang_tidy_recheck(files, state.baseline);
            if (change.empty()) {
                return;
            }
            out.extra  = change;
            out.status = "  ⚙ clang-tidy recheck (" + std::to_string(files.size()) + " file(s))\n";
        }
    } // namespace

    // NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
    std::string clang_tidy_title(tool_title_context const& ctx) {
        bool fix = false;
        for (auto const arg : ctx.args) {
            if (arg == "+fix" || arg == "+fix-errors") {
                fix = true;
            }
        }
        auto const operand = first_title_operand(ctx.args, {"--head"});
        if (fix) {
            if (!operand.empty()) {
                return "Fix lint in " + title_basename(operand);
            }
            return "Fix clang-tidy issues";
        }
        if (!operand.empty()) {
            return "Lint " + title_basename(operand);
        }
        return "Run clang-tidy";
    }

    DANA_TOOL({
      .name              = "clang-tidy",
      .summary           = "Runs `clang-tidy` on the provided files and outputs a prompt to fix the identified "
                           "issues. If no files are provided, the files already mentioned earlier in the chain "
                           "(for example by `.read`) are used; otherwise `fzf -m` is used to choose them "
                           "interactively. Supports +headers, +fix, +fix-errors, +fix-dry, +worklist and "
                           "+suppress.",
      .tool_summary      = "Run clang-tidy on source files and report the diagnostics for those files (included-header "
                           "warnings are dropped unless `headers` is set). `fix` applies clang-tidy's auto-fixes and "
                           "reports what remains; `worklist` and `suppress` change the report shape.",
      .render_help_fn    = help_clang_tidy | dana::as_help,
      .step_fn           = &execute_clang_tidy,
      .title_fn          = &clang_tidy_title,
      .permission_action = "shell",
      .input             = schema::make_input(
        {
          schema::mode_flag("config", "Also embed the `.clang-tidy` configuration files in the output."),
          schema::mode_flag("headers", "Keep diagnostics from included headers too."),
          schema::mode_flag("fix", "Apply clang-tidy's auto-fixes first, show the diff, then report the remainder."),
          schema::mode_flag("fix-errors", "Like `fix`, but also apply fixes when compilation errors are present."),
          schema::mode_flag("fix-dry", "Report how many fix-it sets are available without writing any file."),
          schema::mode_flag("worklist", "Emit a numbered `line:col check` worklist per file."),
          schema::mode_flag("suppress", "Emit ready-to-paste NOLINT suppressions per file."),
          schema::int_flag("head", "Keep only the first N lines of the reported output."),
        },
        {schema::argument("FILE", "The source file(s) to check.", true, true)}),
      .tool_available_fn    = &tidy_tool_available,
      .guidance_fn          = &clang_tidy_guidance,
      .after_batch_fn       = &tidy_after_batch,
      .category             = dana::tool_category::code,
      .required_for_call_fn = &clang_tidy_required_for_call,
      .required             = access::executable,
    });

} // namespace dana
