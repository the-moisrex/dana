#include "../core/fs.hpp"
#include "../core/git.hpp"
#include "../core/strings.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"
#include "../toolkit/paths_extract.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace dana {

    namespace {

        using dana::text::strip_trailing_newlines;

        // Port of the inline hit parser: split a "path:line:col" token into the
        // path (up to the first colon, minus one trailing colon) and the line number.
        std::pair<std::string, std::string> parse_hit(std::string_view raw) {
            std::size_t const colon = raw.find(':');
            auto              clean = std::string(colon == std::string_view::npos ? raw : raw.substr(0, colon));
            if (!clean.empty() && clean.back() == ':') {
                clean.pop_back();
            }
            auto const  rest = raw.substr(clean.size());
            std::string line_num;
            if (rest.size() >= 2 && rest[0] == ':') {
                std::size_t index = 1;
                while (index < rest.size() && rest[index] >= '0' && rest[index] <= '9') {
                    ++index;
                }
                if (index > 1) {
                    line_num = rest.substr(1, index - 1);
                }
            }
            return {clean, line_num};
        }

        // git ls-files --error-unmatch <path>: true when the index tracks it.
        bool git_tracked(std::string_view path) noexcept try { return git::is_tracked(".", path); } catch (...) {
            return false;
        }

        // `wc -l < file`: number of newline bytes.
        std::int64_t count_newlines(std::string_view content) {
            std::int64_t count = 0;
            for (char const character : content) {
                if (character == '\n') {
                    ++count;
                }
            }
            return count;
        }

        // sed's line model — trailing newline does not create a phantom last line.
        std::vector<std::string> to_sed_lines(std::string_view content) {
            std::vector<std::string> lines;
            std::size_t              start = 0;
            while (true) {
                auto const end = content.find('\n', start);
                if (end == std::string::npos) {
                    if (start < content.size()) {
                        lines.emplace_back(content.substr(start));
                    }
                    break;
                }
                lines.emplace_back(content.substr(start, end - start));
                start = end + 1;
                if (start == content.size()) {
                    break;
                }
            }
            return lines;
        }

        static node_task execute_paths() {
            // paths.sh parses its own args (no init_prompt): --context/--head are NOT
            // integer-validated, and --head is only consumed so it is not a path.
            std::string                mode          = "context";
            std::int64_t               context_lines = 10;
            std::optional<std::size_t> head_lines;
            std::string                head_value;
            std::string                sed_error;
            std::string                sed_warnings;
            std::vector<std::string>   file_args;
            for (std::size_t i = 0; i < context.args().size(); ++i) {
                std::string const arg(context.args()[i]);
                if (arg == "--context") {
                    if (i + 1 >= context.args().size()) {
                        throw usage_error{"Missing value for --context\n"};
                    }
                    context_lines = dana::text::to_ll(context.args()[i + 1], 0); // bash $((word)) treats a bare word as
                                                                                 // 0
                    ++i;
                } else if (arg == "--full") {
                    mode = "full";
                } else if (arg == "--head") {
                    if (i + 1 >= context.args().size()) {
                        throw usage_error{"Missing value for --head\n"};
                    }
                    head_value = std::string(context.args()[i + 1]);
                    if (head_value.find_first_not_of("0123456789") != std::string::npos) {
                        sed_error = "sed: -e expression #1, char 3: unexpected ','\n";
                    } else {
                        head_lines = dana::text::to_size(head_value, 0);
                    }
                    ++i;
                } else if (is_number_flag(arg)) {
                    // Accepted so it is not mistaken for a path; paths already renders
                    // line-numbered windows, so there is nothing to add.
                    continue;
                } else {
                    file_args.push_back(arg);
                }
            }

            std::string output;
            if (context.input().piped()) {
                output += embed_stdin(context.input().text(), head_lines);
            }

            std::string const                          stdin_content = strip_trailing_newlines(context.input().text());
            std::optional<std::filesystem::path> const git_root_opt =
              context.env().git_root.empty() ? std::nullopt : std::optional(context.env().git_root);

            // First-seen path -> line number, stdin hits first, then args.
            std::vector<std::string>                         order;
            std::vector<std::pair<std::string, std::string>> hits; // (clean, line_num)

            if (!stdin_content.empty()) {
                toolkit::paths_options options;
                options.base      = std::filesystem::current_path();
                options.repo_root = git_root_opt;
                for (auto const& line : toolkit::extract_paths(stdin_content, options)) {
                    auto [clean, line_num] = parse_hit(line);
                    bool seen              = false;
                    for (auto const& hit : hits) {
                        if (hit.first == clean) {
                            seen = true;
                            break;
                        }
                    }
                    if (!seen) {
                        hits.emplace_back(clean, line_num);
                        order.push_back(clean);
                    }
                }
            }
            for (auto const& arg : file_args) {
                auto [clean, line_num] = parse_hit(arg);
                bool seen              = false;
                for (auto const& hit : hits) {
                    if (hit.first == clean) {
                        seen = true;
                        break;
                    }
                }
                if (!seen) {
                    hits.emplace_back(clean, line_num);
                    order.push_back(clean);
                }
            }

            if (hits.empty()) {
                throw soft_error{"prompt paths: no file paths found\n", std::move(output)};
            }

            // Resolve each unique path and keep only readable, git-tracked files.
            file_filter const        filter = file_filter::from(context.prior(), context.env());
            std::vector<std::string> resolved_files;
            for (auto const& clean : order) {
                auto resolved = filter.resolve(context.env(), clean);
                if (!resolved) {
                    continue;
                }
                if (!filter.selected(*resolved)) {
                    continue;
                }
                if (::access(resolved->c_str(), R_OK) != 0) {
                    continue;
                }
                if (!git_tracked(resolved->string())) {
                    continue;
                }
                resolved_files.push_back(resolved->string());
            }

            if (resolved_files.empty()) {
                throw soft_error{"prompt paths: no tracked files found\n", std::move(output)};
            }

            if (mode == "full") {
                // Delegate to the native files prompt exactly like the script
                // delegates to files.sh.
                std::vector<std::string_view> sub_args;
                sub_args.reserve(resolved_files.size());
                for (auto const& resolved : resolved_files) {
                    sub_args.push_back(resolved);
                }
                auto sub      = run_sub_tool("files", sub_args);
                output       += sub.out();
                sed_warnings += sub.err();
                co_yield output;
                co_return;
            }

            for (auto const& resolved : resolved_files) {
                auto const rel  = fs::relative_path(std::filesystem::path(resolved), git_root_opt);
                auto const lang = infer_lang(std::filesystem::path(resolved));

                // bash looks up the line number by the RESOLVED path (file_lines[$resolved]),
                // which only matches when resolution kept the original relative path.
                std::string line_num;
                for (auto const& hit : hits) {
                    if (hit.first == resolved) {
                        line_num = hit.second;
                        break;
                    }
                }

                if (!line_num.empty()) {
                    std::string const  content = read_file(std::filesystem::path(resolved));
                    std::int64_t const total   = count_newlines(content);
                    std::int64_t const line_no = text::to_ll(line_num, 0);
                    std::int64_t       start   = line_no - context_lines;
                    start                      = std::max<std::int64_t>(start, 1);
                    std::int64_t end           = line_no + context_lines;
                    end                        = std::min(end, total);
                    auto lines                 = to_sed_lines(content);

                    std::string const header =
                      "File " + rel.string() + " around line " + std::to_string(line_no) + " (lines " +
                      std::to_string(start) + "\u2013" + std::to_string(end) + "):\n\n";
                    std::string body;
                    if (start <= end && start >= 1 && static_cast<std::size_t>(end) <= lines.size()) {
                        for (std::int64_t i = start; i <= end; ++i) {
                            body += lines[static_cast<std::size_t>(i - 1)];
                            body += '\n';
                        }
                    }
                    std::string const     fenced = fenced_file_body(lang, body, true);
                    file_attributes const attrs{
                      {"line", std::to_string(line_no)},
                      {"lines", std::format("{}-{}", start, end)},
                    };
                    output += render_file_block(rel.string(), header, fenced, attrs, context.api_mode());
                } else {
                    // embed_file "$resolved" "$rel": no blank after the heading, then
                    // the trimmed file and its closing fence, wrapped in <file>.
                    std::string const header = std::format("File: {}\n", rel.string());
                    std::string       content;
                    if (!sed_error.empty()) {
                        sed_warnings += sed_error;
                    } else {
                        content = trim_context_nl(read_file(std::filesystem::path(resolved)), head_lines);
                    }
                    std::string const body  = fenced_file_body(lang, content);
                    output                 += render_file_block(rel.string(), header, body, {}, context.api_mode());
                }
            }

            co_yield output;
        }

        constexpr std::string_view help_paths = R"HELP(Usage: prompt paths [--context N] [--full] [--head N] [FILE...]
       make 2>&1 | prompt paths [--context N] [--full] [--head N]

Extracts file paths from stdin and/or arguments, resolves each, and embeds only Git-tracked files.

Modes:
  (default)   Show N lines of context around each file:line:col hit
  --full      Embed full file contents (delegates to the files prompt)

Options:
  --context N  Lines of context before/after each hit (default: 10)
  --full       Embed full files instead of context windows
  --head N     Keep only the first N lines (full mode only)
)HELP";
    } // namespace

    std::string paths_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args, {"--context", "--head"});
        if (!operand.empty()) {
            return "Paths " + title_basename(operand);
        }
        return "Paths";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name    = "paths",
      .summary = "Extracts file paths from stdin and/or arguments, resolves each, and embeds only Git-tracked files.",
      .render_help_fn = help_paths | dana::as_help,
      .step_fn        = &execute_paths,
      .title_fn       = &paths_title,
      .category       = dana::tool_category::core,
    });

} // namespace dana
