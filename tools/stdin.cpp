#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <string>

namespace dana {

    namespace {

        static node_task execute_stdin() {
            // bash's `if ! embed_stdin` branch: no piped stdin is a hard error.
            if (!context.input().piped()) {
                throw soft_error{"prompt stdin: No input. Pipe something to stdin.\n"};
            }

            std::string const out = embed_stdin(context.input().text(), std::nullopt);
            context.input().spend();
            co_yield out;
        }

        constexpr std::string_view help_stdin = R"HELP(Usage: prompt stdin

Read from stdin and embed the content as context for the AI.
Pipe something into this prompt to include it in the AI context.
)HELP";
    } // namespace

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "stdin",
      .summary        = "Read from stdin and embed the content as context for the AI. Pipe something into "
                        "this prompt to include it in the AI context.",
      .render_help_fn = help_stdin | dana::as_help,
      .step_fn        = &execute_stdin,
      .category       = dana::tool_category::core,
    });

} // namespace dana
