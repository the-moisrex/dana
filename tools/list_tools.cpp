#include "../runtime/args.hpp"
#include "../runtime/tool_registry.hpp"

#include <algorithm>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace dana {

    static void execute_list_tools_impl(basic_context& v) {
        // list.tools.sh runs init_prompt --no-files, so parse_arguments validates
        // and strips --head before the script's "takes no arguments" check; the
        // value is never used.
        head_lines_or_throw(v);
        for (std::size_t i = 0; i < v.args().size(); ++i) {
            if (v.args()[i] == "--head") {
                ++i;
            } else {
                throw usage_error{"prompt list.tools: takes no arguments\n"};
            }
        }
        auto prompts = all_tools();

        // Sort by name (shared with list/delegate).
        std::vector<tool_descriptor const*> sorted;
        sorted.reserve(prompts.size());
        for (auto const& desc : prompts) {
            sorted.push_back(&desc);
        }
        std::sort(sorted.begin(), sorted.end(), tool_descriptor_less);

        std::string output;

        for (auto const* desc : sorted) {
            output += std::format("=== {} ===\n", std::string(desc->name));

            std::string body;
            if (desc->render_help_fn != nullptr) {
                std::ostringstream oss;
                desc->render_help_fn(oss);
                body = oss.str();
            }
            if (body.empty()) {
                body = "(no help)";
            }
            if (body.back() != '\n') {
                body += '\n';
            }
            output += body;
            output += '\n';
        }

        v.out() = std::move(output);
        v.set_no_clipboard(true);
    }

    static node_task execute_list_tools(basic_context& ctx) {
        execute_list_tools_impl(ctx);
        co_return;
    }

    static void render_help_list_tools(std::ostream& os) {
        os << R"EOF(Usage: prompt list.tools

Print the full help text of every available prompt, one after another.
Bash prompts are shown via their --help output; .txt/.md prompts are
printed in full.

See also: prompt list (short descriptions, one line per prompt).
)EOF";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "list.tools",
      .summary        = "Print the full help text of every available prompt, one after another. Bash prompts are shown "
                        "via their --help output; .txt/.md prompts are printed in full.",
      .render_help_fn = &render_help_list_tools,
      .step_fn        = &execute_list_tools,
      .category       = dana::tool_category::catalog,
    });

} // namespace dana
