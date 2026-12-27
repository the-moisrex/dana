#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/tool_registry.hpp"

#include <algorithm>
#include <iostream>
#include <optional>
#include <string>
#include <unistd.h>
#include <vector>

namespace dana {

    namespace {

        static node_task execute_list() {
            // This prompt embeds no files, so --head is validated (and stripped) but
            // its value is never used.
            head_lines_or_throw();

            bool names_only = false;
            for (std::size_t i = 0; i < context.args().size(); ++i) {
                if (context.args()[i] == "--head") {
                    ++i;
                } else if (context.args()[i] == "--names") {
                    names_only = true;
                } else {
                    throw usage_error{"prompt list: unknown argument: " + std::string(context.args()[i]) + "\n",
                                      {},
                                      true};
                }
            }

            // Sort by name (shared with list.tools/delegate).
            auto const                          prompts = all_tools();
            std::vector<tool_descriptor const*> sorted;
            sorted.reserve(prompts.size());
            for (auto const& desc : prompts) {
                sorted.push_back(&desc);
            }
            std::sort(sorted.begin(), sorted.end(), tool_descriptor_less);

            std::string output;

            if (names_only) {
                for (auto const* desc : sorted) {
                    output += std::string(desc->name) + "\n";
                }
            } else {
                bool const is_tty = isatty(STDOUT_FILENO) != 0;

                if (is_tty) {
                    output += "Prompt              Description\n------              -----------\n";
                }

                for (auto const* desc : sorted) {
                    if (is_tty) {
                        output += std::string(desc->name);
                        output += std::string(18 - std::min<std::size_t>(18, desc->name.size()), ' ');
                        output += std::format("  {}\n", std::string(desc->summary));
                    } else {
                        output += std::string(desc->name) + "\t" + std::string(desc->summary) + "\n";
                    }
                }
            }

            output += std::format("\n{} prompts\n", sorted.size());
            co_yield output;
            context.set_no_clipboard(true);
        }

        constexpr std::string_view help_list = R"HELP(Usage: prompt list [--names]

List all available prompts with a short description.

The description is the first paragraph of the prompt's --help output,
joined into one line.

Options:
  --names        Print only prompt names, one per line (fast: skips --help)
  -h, --help     Show this help
)HELP";
    } // namespace

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "list",
      .summary        = "List all available prompts with a short description.",
      .render_help_fn = help_list | dana::as_help,
      .step_fn        = &execute_list,
      .category       = dana::tool_category::catalog,
    });

} // namespace dana
