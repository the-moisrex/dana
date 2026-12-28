#include "../core/process.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/schema.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_registry.hpp"

#include <cstddef>
#include <filesystem>
#include <ostream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

using dana::context;
using dana::file_filter;
using dana::usage_error;
using dana::process::run_script;

namespace {

    struct [[nodiscard]] grep_options {
        std::string              pattern;
        std::string              path;
        bool                     ignore_case = false;
        std::vector<std::string> include;
        std::size_t              max  = 0;
        std::size_t              head = 0;
    };

    grep_options parse_grep() {
        grep_options opts;
        for (std::size_t i = 0; i < context.args().size(); ++i) {
            std::string_view const arg = context.args()[i];
            if (arg == "-i" || arg == "--ignore-case") {
                opts.ignore_case = true;
            } else if (arg == "--include") {
                if (++i >= context.args().size()) {
                    throw usage_error{"grep: --include needs a glob"};
                }
                opts.include.emplace_back(context.args()[i]);
            } else if (arg == "--max") {
                if (++i >= context.args().size()) {
                    throw usage_error{"grep: --max needs a number"};
                }
                try {
                    opts.max = static_cast<std::size_t>(std::stoull(std::string(context.args()[i])));
                } catch (...) {
                    throw usage_error{"grep: --max needs a number"};
                }
            } else if (arg == "--head") {
                if (++i >= context.args().size()) {
                    throw usage_error{"grep: --head needs a number"};
                }
                try {
                    opts.head = static_cast<std::size_t>(std::stoull(std::string(context.args()[i])));
                } catch (...) {
                    throw usage_error{"grep: --head needs a number"};
                }
            } else if (arg.size() > 1 && arg.front() == '-') {
                throw usage_error{"grep: unknown option " + std::string(arg)};
            } else if (opts.pattern.empty()) {
                opts.pattern = std::string(arg);
            } else if (opts.path.empty()) {
                opts.path = std::string(arg);
            } else {
                throw usage_error{"grep: too many arguments (PATTERN [PATH])"};
            }
        }
        if (opts.pattern.empty()) {
            throw usage_error{"grep: a PATTERN is required"};
        }
        return opts;
    }

    // The engines' positive include globs are only an optimization: AND groups
    // and path-shaped patterns are enforced here. `--null`/`-Z` records are
    // `path\0line:text`, so a path with spaces or colons stays intact.
    std::string filter_grep_output(std::string_view raw, file_filter const& filter) {
        std::string out;
        std::size_t begin = 0;
        while (begin < raw.size()) {
            auto const nul = raw.find('\0', begin);
            if (nul == std::string_view::npos) {
                break;
            }
            auto const newline = raw.find('\n', nul + 1);
            auto const path    = raw.substr(begin, nul - begin);
            auto const rest =
              raw.substr(nul + 1, (newline == std::string_view::npos ? raw.size() : newline) - (nul + 1));

            std::error_code error;
            auto const      absolute = std::filesystem::absolute(std::string(path), error);
            if (!error && filter.selected(absolute)) {
                out.append(path);
                out.push_back(':');
                out.append(rest);
                out.push_back('\n');
            }
            begin = newline == std::string_view::npos ? raw.size() : newline + 1;
        }
        return out;
    }

    std::string run_grep(grep_options const& opts, file_filter const& filter) {
        bool const filtered = filter.has_patterns();
        if (run_script("command -v rg >/dev/null 2>&1").exit_code == 0) {
            std::vector<std::string> argv{
              "rg",
              "--line-number",
              "--no-heading",
              "--color",
              "never",
              "--with-filename",
              "--sort",
              "path",
            };
            if (filtered) {
                argv.emplace_back("--null");
            }
            if (opts.ignore_case) {
                argv.emplace_back("-i");
            }
            for (auto const& glob : opts.include) {
                argv.emplace_back("-g");
                argv.emplace_back(glob);
            }
            for (auto const& glob : filter.rg_globs()) {
                argv.emplace_back("-g");
                argv.emplace_back(glob);
            }
            for (auto const& glob : filter.rg_includes()) {
                argv.emplace_back("-g");
                argv.emplace_back(glob);
            }
            if (opts.max > 0) {
                argv.emplace_back("-m");
                argv.emplace_back(std::to_string(opts.max));
            }
            argv.emplace_back("-e");
            argv.emplace_back(opts.pattern);
            argv.emplace_back(opts.path);
            auto const res = dana::process::command(argv).discard_stderr().run();
            if (res.exit_code == 0 || res.exit_code == 1) {
                return filtered ? filter_grep_output(res.stdout_data, filter) : res.stdout_data;
            }
        }
        // Fallback: recursive grep. `-I` skips binaries, `-n` numbers lines. The
        // include globs are a ripgrep nicety; the plain recursive form is the
        // useful fallback. GNU grep's --exclude/--exclude-dir carry the basename
        // exclusions; a path-shaped one is left to the prompts that can filter.
        std::vector<std::string> argv{"grep", "-rnI"};
        if (filtered) {
            argv.emplace_back("-Z");
        }
        if (opts.ignore_case) {
            argv.emplace_back("-i");
        }
        for (auto const& flag : filter.grep_excludes()) {
            argv.push_back(flag);
        }
        for (auto const& flag : filter.grep_includes()) {
            argv.push_back(flag);
        }
        argv.emplace_back("-e");
        argv.emplace_back(opts.pattern);
        argv.emplace_back(opts.path);
        auto const res = dana::process::command(argv).discard_stderr().run();
        return filtered ? filter_grep_output(res.stdout_data, filter) : res.stdout_data;
    }

    void complete_grep(dana::completion_request const& req, std::ostream& out) {
        auto const* desc = dana::find_tool("grep");
        if (desc != nullptr && desc->input.has_value()) {
            dana::schema::complete(*desc->input, req, out);
        }
    }

    constexpr std::string_view kGrepSummary =
      "Search file contents for a pattern with ripgrep (like opencode's grep tool), printing path:line:text.";

    dana::schema::input grep_schema() {
        return dana::schema::make_input(
          {
            dana::schema::bool_flag("ignore-case", "Case-insensitive search", "i"),
            dana::schema::multi_flag("include", "Only search files matching this glob (repeatable)", "GLOB"),
            dana::schema::int_flag("max", "Stop after N matches per file"),
            dana::schema::int_flag("head", "Keep only the first N matching lines"),
          },
          {
            dana::schema::argument("PATTERN", "Regular expression to search for", true),
            dana::schema::argument("PATH", "File or directory to search (default: the current directory)"),
          });
    }

    dana::node_task execute_grep() {
        file_filter const filter = file_filter::from(context.prior(), context.env());
        grep_options      opts   = parse_grep();
        if (opts.path.empty()) {
            opts.path = filter.has_root() ? filter.root().string() : ".";
        }
        std::string out = run_grep(opts, filter);

        if (opts.head > 0) {
            std::size_t lines = 0;
            std::size_t cut   = out.size();
            for (std::size_t i = 0; i < out.size(); ++i) {
                if (out[i] != '\n') {
                    continue;
                }
                if (++lines >= opts.head) {
                    cut = i + 1;
                    break;
                }
            }
            out.resize(cut);
        }
        if (out.empty()) {
            throw dana::soft_error{"grep: no matches\n"};
        }
        co_yield out;
    }

    std::string render_help_grep() {
        std::string out;
        out += R"EOF(Usage: prompt grep [options] PATTERN [PATH]

Search the contents of files under PATH (default: the current directory) for the
regular expression PATTERN, printing `path:line:text` per match via ripgrep
(`rg`) and falling back to `grep -rnI`. Use `--include` to restrict the files
searched; binary files are skipped. `.files.scope` becomes the default PATH and
`.files.only` / `.files.exclude` patterns restrict the files searched.

Examples:
  prompt grep 'TODO|FIXME' --include '*.cpp' tools/src
  prompt grep -i 'http' README.md
  prompt grep --head 30 'class ' | prompt .extract code

)EOF";
        out += dana::schema::render_options(grep_schema());
        return out;
    }

    std::string grep_title(dana::tool_title_context const& ctx) {
        auto const operand = dana::first_title_operand(
          ctx.args,
          {"--include", "--exclude", "--head", "--context", "-U", "-e", "--regexp", "-g", "--glob"});
        if (!operand.empty()) {
            return "Search " + std::string(operand);
        }
        return "Search";
    }

} // namespace

// This file is the prompt: it implements it and registers it at static-init time
// (no central list — see sdk/tool_registry.hpp). The summary is a
// static-storage string_view; `register_tool` keeps the view, so never pass a
// temporary std::string here.
// NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
DANA_TOOL({
  .name              = "grep",
  .summary           = kGrepSummary,
  .render_help_fn    = &render_help_grep,
  .step_fn           = &execute_grep,
  .complete_fn       = &complete_grep,
  .title_fn          = &grep_title,
  .permission_action = "grep",
  .input             = grep_schema(),
  .category          = dana::tool_category::core,
  .required          = dana::access::read,
});
