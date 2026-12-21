#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace dana {

    static void execute_refactor_impl(basic_context& v) {
        auto opts = file_options_or_throw(v);

        std::string output = R"PROMPT(Refactor this while preserving behavior.
Focus on clarity, structure, duplication removal, naming, cohesion, and simplifying control flow without changing the intended behavior.
Briefly explain the refactor plan, then provide a git diff for the recommended changes.
Keep the diff as small and safe as possible.

)PROMPT";

        std::string error;
        auto        sources = collect_file_args(v);
        for (auto const& file : sources.files) {
            output += embed_file_block(file, opts, v.api_mode());
        }
        for (auto arg : sources.missing) {
            error += "Warning: File '" + std::string(arg) +
                     "' not found or is not a "
                     "regular file.\n";
        }

        v.out()               = std::move(output);
        v.diagnostic_buffer() = std::move(error);
    }

    static node_task execute_refactor(basic_context& ctx) {
        execute_refactor_impl(ctx);
        co_return;
    }

    static void render_help_refactor(std::ostream& os) {
        os << file_usage_help("refactor") << R"EOF(
Refactor this while preserving behavior.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "refactor",
      .summary        = "Refactor this while preserving behavior.",
      .render_help_fn = &render_help_refactor,
      .step_fn        = &execute_refactor,
      .category       = dana::tool_category::code,
    });

} // namespace dana
