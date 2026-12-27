#include "../core/process.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace dana {

    namespace {

        static node_task execute_readme() {
            auto const opts = file_options_or_throw();

            std::string output = R"PROMPT(You are a technical documentation expert.
Generate or improve a comprehensive README.md based on the provided code and context.

The README should include:
1. Project name and a concise one-line description
2. Features and key capabilities
3. Installation instructions (copy-pasteable)
4. Quick start / usage examples
5. Configuration options (if any)
6. API reference (for libraries)
7. Contributing guidelines (if applicable)
8. License

Guidelines:
- Write for someone who has never seen this project before
- Use concrete examples, not abstract descriptions
- Keep it scannable: headers, lists, code blocks
- Do not invent features that are not present in the code
- Match the tone to the project (professional for libraries, friendly for tools)

)PROMPT";

            // readme.sh: `git rev-parse --is-inside-work-tree` gates the project
            // structure block; the listing is the locale-collated `ls -1 <root> |
            // head -30` the script runs, so run it verbatim.
            if (!context.env().git_root.empty()) {
                output                           += "Project structure:\n\n```text\n";
                std::string const        root     = context.env().git_root.string();
                std::vector<std::string> storage  = {"bash", "-c", "ls -1 \"$1\" 2>/dev/null | head -30"};
                storage.push_back(root); // $0
                storage.push_back(root); // $1
                output += dana::process::run_command(storage).stdout_data;
                output += "```\n\n";
            }

            std::string error;
            auto const  sources = collect_file_args();
            for (auto const& file : sources.files) {
                output += embed_file_block(file, opts, context.api_mode());
            }
            warn_missing_files(error, sources.missing);

            co_yield output;
            context.diagnostic_buffer() = std::move(error);
        }

        static std::string render_help_readme() {
            std::string out;
            out += file_usage_help("readme", "[FILE...]", "echo \"project description\"");
            out += R"EOF(
Generates or improves a README.md for the provided code or project description.
If code files are provided, analyzes them to generate accurate documentation.

Options:
)EOF";
            out += file_options_help("the embedded context");
            return out;
        }
    } // namespace

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "readme",
      .summary        = "Generates or improves a README.md for the provided code or project description. If code "
                        "files are provided, analyzes them to generate accurate documentation.",
      .render_help_fn = &render_help_readme,
      .step_fn        = &execute_readme,
      .category       = dana::tool_category::code,
    });

} // namespace dana
