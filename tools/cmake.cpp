#include "../core/fs.hpp"
#include "../core/git.hpp"
#include "../core/process.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <regex>
#include <string>
#include <vector>

namespace dana {

    namespace {

        std::vector<std::string> split_lines(std::string_view text) {
            std::vector<std::string> lines;
            std::size_t              start = 0;
            while (start <= text.size()) {
                std::size_t const end = text.find('\n', start);
                if (end == std::string::npos) {
                    if (start < text.size()) {
                        lines.emplace_back(text.substr(start));
                    }
                    break;
                }
                lines.emplace_back(text.substr(start, end - start)); // keep blank lines, like awk
                start = end + 1;
            }
            return lines;
        }

        // Port of the --strip-lists awk: contiguous lines that are only a source/header
        // file name collapse to a single comment, reset on any other line.
        std::string strip_source_lists(std::string_view const content) {
            static std::regex const src_re(R"(^[ \t]*[A-Za-z0-9_./-]+\.(cpp|cc|cxx|hpp|hh|h|c|ixx)[ \t]*$)");
            std::string             stripped = std::string(content);
            while (!stripped.empty() && stripped.back() == '\n') {
                stripped.pop_back();
            }

            std::string out;
            bool        in_list = false;
            for (auto const& line : split_lines(stripped)) {
                if (std::regex_match(line, src_re)) {
                    if (!in_list) {
                        out     += "    # ... source file list omitted ...\n";
                        in_list  = true;
                    }
                } else {
                    out     += line;
                    out     += '\n';
                    in_list  = false;
                }
            }
            return out;
        }

    } // namespace

    static node_task execute_cmake() {
        // init_prompt -> parse_arguments runs first (validates --head); the script
        // then walks the remaining args for its own flags.
        auto const opts      = file_options_or_throw();
        auto       remaining = positional_args();

        std::vector<std::string> exclude_patterns;
        bool                     strip_lists = false;
        for (std::size_t i = 0; i < remaining.size(); ++i) {
            auto const a = remaining[i];
            if (a == "--exclude") {
                if (i + 1 >= remaining.size()) {
                    throw usage_error{"Missing value for --exclude\n"};
                }
                exclude_patterns.emplace_back(remaining[++i]);
            } else if (a == "--strip-lists") {
                strip_lists = true;
            }
            // any other token is discarded, exactly like the script's `*)` branch.
        }

        std::string output;
        output += R"PROMPT(Here is the complete CMake configuration for the current project.
Please review the build setup, dependencies, and target structures.

)PROMPT";

        std::vector<std::string> files;
        std::string              search_dir;
        if (!context.env().git_root.empty()) {
            try {
                files = git::tracked_files(context.env().git_root.string(), {"*CMakeLists.txt", "*.cmake"});
            } catch (...) {
                files.clear();
            }
            search_dir = context.env().git_root.string();
        } else {
            for (auto& f :
                 split_lines(dana::process::run_command(
                               {"bash", "-c", R"(find . -type f \( -name CMakeLists.txt -o -name "*.cmake" \))"})
                               .stdout_data))
            {
                if (f.starts_with("./")) {
                    f = f.substr(2);
                }
                files.push_back(f);
            }
            search_dir = ".";
        }

        for (auto const& f : files) {
            bool exclude = false;
            for (auto const& pat : exclude_patterns) {
                if (f.contains(pat)) {
                    exclude = true;
                    break;
                }
            }
            if (exclude) {
                continue;
            }

            std::filesystem::path const file_path = std::filesystem::path(search_dir) / f;
            std::error_code             ec;
            if (!std::filesystem::is_regular_file(file_path, ec)) {
                continue;
            }

            std::string content = read_file(file_path);
            if (strip_lists) {
                content = strip_source_lists(content);
            }

            std::string const header = std::format("File: {}\n\n", f);
            std::string const body   = fenced_file_body(
              "cmake",
              number_lines(trim_context_nl(content, opts.head_lines), opts.numbered),
              true,
              "    ");
            output += render_file_block(f, header, body, {}, context.api_mode());
        }

        co_yield output;
    }

    static std::string render_help_cmake() {
        std::string out;
        out += file_usage_help("cmake", "[--exclude PATTERN] [--strip-lists]", "");
        out += R"EOF(
Gathers all CMakeLists.txt and *.cmake files in the current project to provide full context on the CMake build setup.

Options:
)EOF";
        out += file_options_help("each file");
        out +=
          R"EOF(  --exclude PATTERN Exclude files or directories matching the pattern (can be specified multiple times)
  --strip-lists     Replace long lists of source files (.c, .cpp, .h, etc.) with a comment to save context window space
)EOF";
        return out;
    }

    std::string cmake_title(tool_title_context const&) {
        return "CMake files";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "cmake",
      .summary        = "Gathers all CMakeLists.txt and *.cmake files in the current project to provide full "
                        "context on the CMake build setup.",
      .render_help_fn = &render_help_cmake,
      .step_fn        = &execute_cmake,
      .title_fn       = &cmake_title,
      .category       = dana::tool_category::code,
    });

} // namespace dana
