#include "../core/process.hpp"
#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <string>
#include <vector>

namespace {
    void execute_cppman_impl(dana::basic_context& v) {
        auto const head_lines = head_lines_or_throw(v);

        auto const pages = positional_args(v);

        if (!dana::process::tool_exists("cppman")) {
            throw dana::soft_error{
              "Error: cppman is not installed. Please install it (e.g., pip install cppman or your "
              "package manager).\n"};
        }

        std::string output;
        output += "Below is the C++ documentation from cppreference (via cppman) for the requested topics.\n\n";

        for (auto const& page : pages) {
            output += std::format("Topic: {}\n", page);
            output += "```text\n";

            // cppman "$page" 2>/dev/null | col -bx — col's status gates the branch;
            // cppman's stderr is discarded exactly like the script.
            std::vector<std::string> storage = {"bash", "-c", "cppman \"$0\" 2>/dev/null | col -bx", page};
            auto const               result  = dana::process::run_command(storage);

            if (result.exit_code == 0) {
                std::string stripped = result.stdout_data;
                while (!stripped.empty() && stripped.back() == '\n') {
                    stripped.pop_back();
                }
                if (!stripped.empty()) {
                    output += dana::trim_context_nl(result.stdout_data, head_lines);
                } else {
                    output += std::format("No documentation content found for '{}'.\n", page);
                }
            } else {
                output += "Failed to fetch documentation for '" + page +
                          "'. (Are you sure it is a valid C++ standard library symbol?)\n";
            }
            output += "```\n\n";
        }

        v.out() = std::move(output);
    }

    static dana::node_task execute_cppman(dana::basic_context& ctx) {
        execute_cppman_impl(ctx);
        co_return;
    }

    void render_help_cppman(std::ostream& os) {
        os << R"EOF(Usage: prompt cppman [--head N] [PAGE...]
       some-command | prompt cppman [--head N] [PAGE...]

Fetches C++ documentation for the specified standard library components using `cppman`
(which pulls from cppreference.com) and appends it to the prompt context.

Options:
  --head N   Keep only the first N lines of the embedded context
)EOF";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "cppman",
      .summary        = "Fetches C++ documentation for the specified standard library components using `cppman` "
                        "(which pulls from cppreference.com) and appends it to the prompt context.",
      .render_help_fn = &render_help_cppman,
      .step_fn        = &execute_cppman,
      .category       = dana::tool_category::code,
    });

} // namespace
