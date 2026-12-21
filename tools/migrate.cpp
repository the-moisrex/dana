#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace dana {

    static void execute_migrate_impl(basic_context& v) {
        auto opts = file_options_or_throw(v);

        std::string output = R"PROMPT(You are a code migration expert.
Help migrate the provided code from its current state to the target framework, API, or language version.

Approach:
1. Identify the current framework/API/version from the code.
2. Identify the target from the task description or infer from context.
3. List the breaking changes and deprecations that affect this code.
4. Provide the migrated code as a git diff, preserving behavior.
5. Note any manual steps required (config changes, dependency updates, data migrations).
)PROMPT";
        output +=
          "\nGuidelines:\n- Preserve existing behavior unless explicitly asked to change it\n- Make the smallest safe "
          "changes necessary\n- Prefer mechanical transformations that can be verified\n- Flag any semantic changes "
          "that "
          "cannot be done automatically\n- Update imports, function signatures, and deprecated patterns\n\n";

        std::string error;
        auto        sources = collect_file_args(v);
        for (auto const& file : sources.files) {
            output += embed_file_block(file, opts, v.api_mode());
        }
        warn_missing_files(error, sources.missing);

        v.out()               = std::move(output);
        v.diagnostic_buffer() = std::move(error);
    }

    static node_task execute_migrate(basic_context& ctx) {
        execute_migrate_impl(ctx);
        co_return;
    }

    static void render_help_migrate(std::ostream& os) {
        os << file_usage_help("migrate", "[FILE...]", "echo \"migration task\"") << R"EOF(
Code migration assistance prompt.
Helps migrate code between frameworks, APIs, language versions, or patterns.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "migrate",
      .summary        = "Code migration assistance prompt. Helps migrate code between frameworks, "
                        "APIs, language versions, or patterns.",
      .render_help_fn = &render_help_migrate,
      .step_fn        = &execute_migrate,
      .category       = dana::tool_category::code,
    });

} // namespace dana
