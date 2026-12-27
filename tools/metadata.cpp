#include "../runtime/basic_context.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <array>
#include <string>
#include <string_view>

namespace dana {

    namespace {

        static node_task execute_metadata() {
            // metadata.sh's loop walks the ORIGINAL arguments, ignoring everything
            // that is not --format/-f.
            std::string format = "json";
            for (std::size_t i = 0; i < context.args().size(); ++i) {
                if (context.args()[i] == "--format" || context.args()[i] == "-f") {
                    if (i + 1 >= context.args().size()) {
                        throw usage_error{"Missing value for --format\n"};
                    }
                    format = std::string(context.args()[i + 1]);
                    ++i;
                }
            }

            // bash's ${format^^} — ASCII upper-casing.
            std::string upper = format;
            for (char& character : upper) {
                if (character >= 'a' && character <= 'z') {
                    character = static_cast<char>(character - 'a' + 'A');
                }
            }

            std::string output;
            output +=
              R"PROMPT(Analyze the input and generate comprehensive metadata representing its core attributes, entities, purpose, and context.
)PROMPT";
            output += std::format("Output the metadata strictly in {} format.\n", upper);
            output += "Ensure the output is well-structured, valid " + format +
                      ", and enclosed in a single markdown code block so it can be easily extracted and "
                      "parsed.\n";
            output += '\n';

            co_yield output;
        }

        constexpr std::string_view help_metadata = R"HELP(Usage: prompt metadata [--format FORMAT]

Analyze the provided inputs and generate structured metadata representing them.

Options:
  --format, -f     Output format for the metadata (e.g., json, xml, yaml, toml, conf). Default: json
)HELP";

        // The output formats metadata.sh documents in its help text.
        static void complete_metadata(completion_request const& req, std::ostream& out) {
            static constexpr std::array<std::string_view, 5> kFormats = {"json", "xml", "yaml", "toml", "conf"};
            if (dana::completion::write_values_after_flag(out, req, "--format", kFormats)) {
                return;
            }
            dana::completion::write_values_after_flag(out, req, "-f", kFormats);
        }
    } // namespace

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "metadata",
      .summary        = "Analyze the provided inputs and generate structured metadata representing "
                        "them.",
      .render_help_fn = help_metadata | dana::as_help,
      .step_fn        = &execute_metadata,
      .complete_fn    = &complete_metadata,
      .category       = dana::tool_category::other,
    });

} // namespace dana
