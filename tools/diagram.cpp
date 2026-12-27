#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <array>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    static node_task execute_diagram() {
        // diagram.sh runs init_prompt (which already validated --head) before its
        // own --type loop, so --head errors win.
        auto const opts = file_options_or_throw();

        // diagram.sh's loop walks the ORIGINAL arguments, not the parsed ARGS.
        std::string diagram_type = "mermaid";
        for (std::size_t i = 0; i < context.args().size(); ++i) {
            if (context.args()[i] == "--type" || context.args()[i] == "-t") {
                if (i + 1 >= context.args().size()) {
                    throw usage_error{"Missing value for --type\n"};
                }
                diagram_type = std::string(context.args()[i + 1]);
                ++i;
            }
        }

        std::string output;
        output += R"PROMPT(You are a software architecture diagramming expert.
Generate a clear, accurate diagram from the provided code or description.

)PROMPT";
        output += std::format("Output format: {}\n", diagram_type);
        output += R"PROMPT(
Guidelines:
- Capture the essential relationships, not every detail
- Use meaningful labels on all nodes and edges
- Group related components together
- For sequence diagrams, show the most important interactions
- For class diagrams, show inheritance, composition, and key methods
- For flowcharts, show decision points and error paths
- Include a brief legend or title if the diagram is complex

If the code is complex, produce multiple focused diagrams rather than one overwhelming diagram.
)PROMPT";
        output += '\n';

        std::string error;
        auto const  sources = collect_file_args();
        for (auto const& file : sources.files) {
            output += embed_file_block(file, opts, context.api_mode());
        }
        warn_missing_files(error, sources.missing);

        co_yield output;
        context.diagnostic_buffer() = std::move(error);
    }

    static std::string render_help_diagram() {
        std::string out;
        out += file_usage_help("diagram", "[--type TYPE] [FILE...]", "echo \"task description\"");
        out += R"EOF(
Generates code diagrams (Mermaid, PlantUML, ASCII) from source code or descriptions.

Options:
)EOF";
        out += file_options_help("the embedded context");
        out += R"EOF(  --type, -t     Diagram type: mermaid (default), plantuml, ascii, flowchart, sequence, class
)EOF";
        return out;
    }

    // The diagram types diagram.sh accepts, from its own help text.
    static void complete_diagram(completion_request const& req, std::ostream& os) {
        static constexpr std::array<std::string_view, 6> kTypes = {
          "mermaid",
          "plantuml",
          "ascii",
          "flowchart",
          "sequence",
          "class",
        };
        if (dana::completion::write_values_after_flag(os, req, "--type", kTypes)) {
            return;
        }
        dana::completion::write_values_after_flag(os, req, "-t", kTypes);
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "diagram",
      .summary        = "Generates code diagrams (Mermaid, PlantUML, ASCII) from source code or "
                        "descriptions.",
      .render_help_fn = &render_help_diagram,
      .step_fn        = &execute_diagram,
      .complete_fn    = &complete_diagram,
      .category       = dana::tool_category::code,
    });

} // namespace dana
