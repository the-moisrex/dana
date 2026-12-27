#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_descriptor.hpp"
#include "../toolkit/whatwg.hpp"

#include <format>
#include <stdexcept>
#include <string>
#include <vector>

namespace dana {

    namespace {

        static node_task execute_whatwg_url_specs() {
            auto const head_lines = input_head_lines_or_throw();

            auto sections = positional_args();

            std::string output = R"PROMPT(Review the following sections from the WHATWG URL specification.
Ensure that any code, fixes, or analysis strictly adhere to these standard algorithms and definitions.

)PROMPT";

            if (sections.empty()) {
                // No queries: the help is streamed verbatim inside a code fence (no
                // --input-head applied here), preceded by the stderr warning.
                output += "```text\n";
                output += toolkit::whatwg_help();
                output += "```\n\n";
                co_yield output;
                context.diagnostic_buffer() =
                  "Warning: No queries provided. Use 'list' to see sections or provide specific keywords.\n";
                co_return;
            }

            std::string joined;
            for (std::size_t i = 0; i < sections.size(); ++i) {
                if (i != 0U) {
                    joined += ' ';
                }
                joined += sections[i];
            }
            output += std::format("Querying WHATWG URL specification for: {}\n\n", joined);
            output += "```markdown\n";

            std::vector<std::string> queries;
            queries.reserve(sections.size());
            for (auto const& section : sections) {
                queries.emplace_back(section);
            }

            try {
                output += trim_context_nl(toolkit::whatwg_query(queries), head_lines);
            } catch (std::exception const& error) {
                context.diagnostic_buffer() = std::format("whatwg-url-specs: {}\n", error.what());
            }
            output += "```\n\n";

            co_yield output;
        }

        constexpr std::string_view help_whatwg_url_specs =
          R"HELP(Usage: prompt whatwg-url-specs [--input-head N] [SECTIONS...]

Fetches relevant sections of the WHATWG URL specification and adds them to the prompt context.

Several sections can be requested in a single call:
       prompt whatwg-url-specs path-state authority-state host-state path-start-state

Options:
  --input-head N   Keep only the first N lines of the embedded context
)HELP";
    } // namespace

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name    = "whatwg-url-specs",
      .summary = "Fetches relevant sections of the WHATWG URL specification and adds them to the prompt context.",
      .render_help_fn = help_whatwg_url_specs | dana::as_help,
      .step_fn        = &execute_whatwg_url_specs,
      .category       = dana::tool_category::code,
    });

} // namespace dana
