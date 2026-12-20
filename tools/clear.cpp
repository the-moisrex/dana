#include "../runtime/basic_context.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_registry.hpp"

#include <ostream>
#include <string>

namespace dana {

    static void render_help_clear(std::ostream& os);

    static node_task clear_node(basic_context& ctx) {
        if (!ctx.args().empty()) [[unlikely]] {
            throw usage_error{"prompt clear: does not take arguments\n" + help_text(render_help_clear)};
        }

        // A silent passthrough-like sink: it emits nothing and clears the
        // accumulated chain context immediately. Already-emitted output and the
        // clipboard are untouched.
        ctx.set_no_clipboard(true);
        ctx.clear();
        co_await ctx.next();
    }

    static void render_help_clear(std::ostream& os) {
        os << R"EOF(Usage: prompt <other prompts...> .clear

Reset the accumulated chain context so later prompts and sinks start a new,
independent section. Output already printed and the clipboard are kept; what is
discarded is everything a later sink would otherwise inherit: the accumulated
chain text, the filename hint, the redaction note and the source-batch failure
taint. Piped stdin that has not been consumed yet is discarded as well.

`.flush [FILE|DIR] [options]` is `.save` followed by `.clear`: it writes the
context to disk first and clears only if the write succeeds.

Examples:
  prompt .tse khodro .chat.grok .save khodro.md .clear .tse foolad .chat.grok .save foolad.md
  prompt .note "first task" .chat.grok .clear .note "unrelated second task" .chat.grok
)EOF";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name    = "clear",
      .summary = "Reset the accumulated chain context so later prompts and sinks start a new, independent section.",
      .render_help_fn = &render_help_clear,
      .step_fn        = &clear_node,
      .role           = chain_role::sink,
      .stream_output  = false,
      .category       = dana::tool_category::core,
    });

} // namespace dana
