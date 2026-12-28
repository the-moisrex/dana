#include "../runtime/basic_context.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <ostream>
#include <string>

namespace dana {

    constexpr std::string_view help_clear = R"HELP(Usage: prompt <other prompts...> .clear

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
)HELP";

    static node_task clear_node() {
        if (!context.args().empty()) [[unlikely]] {
            throw usage_error{"prompt clear: does not take arguments\n" + std::string(help_clear)};
        }

        // A silent passthrough-like sink: it emits nothing and clears the
        // accumulated chain context immediately. Already-emitted output and the
        // clipboard are untouched.
        context.set_no_clipboard(true);
        context.clear();
        co_await context.next();
    }

    std::string clear_title(tool_title_context const&) {
        return "Clear context";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name    = "clear",
      .summary = "Reset the accumulated chain context so later prompts and sinks start a new, independent section.",
      .render_help_fn = help_clear | dana::as_help,
      .step_fn        = &clear_node,
      .role           = chain_role::sink,
      .title_fn       = &clear_title,
      .stream_output  = false,
      .category       = dana::tool_category::core,
    });

} // namespace dana
