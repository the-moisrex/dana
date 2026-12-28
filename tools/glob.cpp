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
#include <format>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    namespace {

        struct glob_options {
            std::string pattern;
            std::string path;
            std::size_t head = 0;
        };

        glob_options parse_glob() {
            glob_options opts;
            for (std::size_t i = 0; i < context.args().size(); ++i) {
                std::string_view const arg = context.args()[i];
                if (arg == "--path") {
                    if (++i >= context.args().size()) {
                        throw usage_error{"glob: --path needs a directory"};
                    }
                    opts.path = std::string(context.args()[i]);
                } else if (arg == "--head") {
                    if (++i >= context.args().size()) {
                        throw usage_error{"glob: --head needs a number"};
                    }
                    try {
                        opts.head = static_cast<std::size_t>(std::stoull(std::string(context.args()[i])));
                    } catch (...) {
                        throw usage_error{"glob: --head needs a number"};
                    }
                } else if (arg.size() > 1 && arg.front() == '-') {
                    throw usage_error{"glob: unknown option " + std::string(arg)};
                } else if (opts.pattern.empty()) {
                    opts.pattern = std::string(arg);
                } else {
                    throw usage_error{"glob: at most one PATTERN"};
                }
            }
            return opts;
        }

        bool have_rg() {
            auto const res = process::run_script("command -v rg >/dev/null 2>&1");
            return res.exit_code == 0;
        }

        std::string run_glob(glob_options const& opts, file_filter const& filter) {
            std::string out;
            bool        ran = false;
            if (have_rg()) {
                std::vector<std::string> argv{"rg", "--files", "--color", "never", "--sort", "path"};
                if (!opts.pattern.empty() && opts.pattern != "*") {
                    argv.emplace_back("-g");
                    argv.emplace_back(opts.pattern);
                }
                for (auto const& glob : filter.rg_globs()) {
                    argv.emplace_back("-g");
                    argv.emplace_back(glob);
                }
                argv.emplace_back(opts.path);
                auto const res = process::command(argv).discard_stderr().run();
                if (res.exit_code == 0 || res.exit_code == 1) {
                    out = res.stdout_data;
                    ran = true;
                }
            }
            if (!ran) {
                // Fallback: find only understands a basename glob, which is the common case.
                std::string const name   = opts.pattern.empty() ? "*" : opts.pattern;
                auto const        extras = std::array<std::string, 3>{"glob", opts.path, name};
                auto const        res =
                  process::run_script(R"(find "$1" -type f -name "$2" 2>/dev/null | sort | sed 's|^\./||')", extras);
                out = res.stdout_data;
            }

            if (!filter.has_patterns()) {
                return out;
            }

            // The filter patterns are exact, so filter the listing in-process; a
            // path-shaped pattern is not expressible as an `rg -g` glob reliably.
            std::string kept;
            std::size_t start = 0;
            while (start <= out.size()) {
                auto const             end = out.find('\n', start);
                std::string_view const line =
                  std::string_view(out).substr(start, end == std::string::npos ? end : end - start);
                if (!line.empty() && filter.selected(std::filesystem::path{std::string(line)})) {
                    kept += line;
                    kept += '\n';
                }
                if (end == std::string::npos) {
                    break;
                }
                start = end + 1;
            }
            return kept;
        }

        void complete_glob(completion_request const& req, std::ostream& out) {
            auto const* desc = find_tool("glob");
            if (desc != nullptr && desc->input.has_value()) {
                schema::complete(*desc->input, req, out);
            }
        }

        constexpr std::string_view kGlobSummary = "List the files matching a glob pattern, sorted by path.";

        schema::input glob_schema() {
            return schema::make_input(
              {
                schema::str_flag("path",
                                 "Directory to search in (default: the git root, then the current directory)",
                                 "DIR"),
                schema::int_flag("head", "Keep only the first N paths"),
              },
              {
                schema::argument("PATTERN", "Glob pattern to match, e.g. '**/*.cpp' (default: every file)"),
              });
        }

        static node_task execute_glob() {
            file_filter const filter = file_filter::from(context.prior(), context.env());
            glob_options      opts   = parse_glob();
            if (opts.path.empty()) {
                opts.path = filter.has_root() ? filter.root().string() : ".";
            }
            std::string out = run_glob(opts, filter);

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
            co_yield out;
        }

        static std::string render_help_glob() {
            std::string out;
            out += R"EOF(Usage: prompt glob [--path DIR] [--head N] [PATTERN]

List the files matching PATTERN, sorted by path, using ripgrep (`rg --files -g`)
and falling back to `find`. With no PATTERN every file is listed. Paths are
printed as `rg` returns them (relative to DIR). `.files.scope` becomes the
default DIR and `.files.only` / `.files.exclude` patterns restrict the listing.

Examples:
  prompt glob '**/*.cpp'
  prompt glob --path src '*.hpp' | prompt .files
  prompt glob --head 50

)EOF";
            out += schema::render_options(glob_schema());
            return out;
        }
    } // namespace

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp). The summary is a
    // static-storage string_view; `register_tool` keeps the view, so never pass a
    // temporary std::string here.
    std::string glob_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args, {"--path", "--head"});
        if (!operand.empty()) {
            return "Glob " + std::string(operand);
        }
        return "Glob files";
    }

    // NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
    DANA_TOOL({
      .name              = "glob",
      .summary           = kGlobSummary,
      .render_help_fn    = &render_help_glob,
      .step_fn           = &execute_glob,
      .complete_fn       = &complete_glob,
      .title_fn          = &glob_title,
      .permission_action = "glob",
      .input             = glob_schema(),
      .category          = dana::tool_category::core,
      .required          = access::read,
    });

} // namespace dana
