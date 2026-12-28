#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <fstream>
#include <iterator>
#include <string>

namespace dana {

    static node_task execute_cat() {
        auto const opts    = file_options_or_throw();
        auto const sources = collect_file_args();

        if (sources.files.size() + sources.missing.size() != 1) {
            throw usage_error{"prompt cat: expected exactly one FILE\n"};
        }
        if (!sources.missing.empty()) [[unlikely]] {
            throw soft_error{
              "prompt cat: file not found or not a regular file: " + std::string(sources.missing.front()) + "\n"};
        }

        auto const&   file = sources.files.front();
        std::ifstream input(file, std::ios::binary);
        if (!input) [[unlikely]] {
            throw soft_error{"prompt cat: cannot read file: " + file.string() + "\n"};
        }

        std::string const content{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
        if (input.bad()) [[unlikely]] {
            throw soft_error{"prompt cat: failed to read file: " + file.string() + "\n"};
        }

        co_yield number_lines(trim_context(content, opts.head_lines), opts.numbered);
    }

    static std::string cat_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args, {"--head", "--input-head"});
        if (!operand.empty()) {
            return "Cat " + title_basename(operand);
        }
        return "Cat file";
    }

    static std::string render_help_cat() {
        std::string out;
        out += file_usage_help("cat", " FILE");
        out += R"EOF(
Append one file's contents as plain prompt text.

The file has no heading or code fence. Available piped stdin is placed before
the file and consumed. The file is unchanged unless --head or --num is used.

Options:
)EOF";
        out += file_options_help("the file", true);
        return out;
    }

    DANA_TOOL({
      .name           = "cat",
      .summary        = "Append one file's contents as plain prompt text.",
      .render_help_fn = &render_help_cat,
      .step_fn        = &execute_cat,
      .title_fn       = &cat_title,
      .category       = dana::tool_category::core,
    });

} // namespace dana
