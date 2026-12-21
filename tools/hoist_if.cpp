#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>

namespace dana {

    static void execute_hoist_if_impl(basic_context& v) {
        auto opts = file_options_or_throw(v);

        std::string output =
          R"PROMPT(Analyze the code below and find opportunities to move if statements outside of for/while loops.
Focus on conditions that are loop-invariant: the condition's result does not change across iterations.
For each opportunity:
  1. Explain why the condition is invariant (what makes it safe to hoist).
  2. Provide a git diff showing the refactored code.
  3. Note any caveats (readability trade-offs, cases where hoisting is invalid).
Do not hoist conditions that depend on the loop variable or mutate state inside the loop.
)PROMPT";
        output += '\n';

        std::string error;
        auto        sources = collect_file_args(v);
        for (auto const& file : sources.files) {
            output += embed_file_block(file, opts, v.api_mode());
        }
        for (auto arg : sources.missing) {
            error += std::format("Warning: File '{}' not found or is not a regular file.\n", std::string(arg));
        }

        v.out()               = std::move(output);
        v.diagnostic_buffer() = std::move(error);
    }

    static node_task execute_hoist_if(basic_context& ctx) {
        execute_hoist_if_impl(ctx);
        co_return;
    }

    static void render_help_hoist_if(std::ostream& os) {
        os << file_usage_help("hoist-if") << R"EOF(
Hoist invariant if statements out of loops for performance.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "hoist-if",
      .summary        = "Hoist invariant if statements out of loops for performance.",
      .render_help_fn = &render_help_hoist_if,
      .step_fn        = &execute_hoist_if,
      .category       = dana::tool_category::code,
    });

} // namespace dana
