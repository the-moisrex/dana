#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace dana {

    static void execute_optimize_prompt_impl(basic_context& v) {
        auto opts = file_options_or_throw(v);

        std::string output =
          R"PROMPT(Act as an expert prompt engineer. Review the provided prompt(s) or instructions below.
Your goal is to optimize the input to create a clearer, more effective, and more robust prompt for an AI assistant.

Provide:
1. A brief critique of the original prompt (identifying ambiguities, missing context, or structural issues).
2. A checklist of the specific improvements made.
3. The completely rewritten, optimized prompt enclosed in a markdown code block so it can be easily copied.

Here is the input to optimize:

)PROMPT";

        std::string error;
        auto        sources = collect_file_args(v);
        for (auto const& file : sources.files) {
            output += embed_file_block(file, opts, v.api_mode());
        }
        warn_missing_files(error, sources.missing);

        v.out()               = std::move(output);
        v.diagnostic_buffer() = std::move(error);
    }

    static node_task execute_optimize_prompt(basic_context& ctx) {
        execute_optimize_prompt_impl(ctx);
        co_return;
    }

    static void render_help_optimize_prompt(std::ostream& os) {
        os << file_usage_help("optimize-prompt", "[FILE...]", "echo \"my rough prompt\"") << R"EOF(
Ask the AI to analyze and improve an input prompt.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "optimize-prompt",
      .summary        = "Ask the AI to analyze and improve an input prompt.",
      .render_help_fn = &render_help_optimize_prompt,
      .step_fn        = &execute_optimize_prompt,
      .category       = dana::tool_category::code,
    });

} // namespace dana
