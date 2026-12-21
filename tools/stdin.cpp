#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <string>

namespace dana {

    static node_task execute_stdin(basic_context& v) {
        // bash's `if ! embed_stdin` branch: no piped stdin is a hard error.
        if (!v.input().piped()) {
            throw soft_error{"prompt stdin: No input. Pipe something to stdin.\n"};
        }

        std::string const dana_yield_chunk(embed_stdin(v.input().text(), std::nullopt));
        v.input().spend();
        co_yield std::string_view(dana_yield_chunk);
    }

    static void render_help_stdin(std::ostream& os) {
        os << R"EOF(Usage: prompt stdin

Read from stdin and embed the content as context for the AI.
Pipe something into this prompt to include it in the AI context.
)EOF";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "stdin",
      .summary        = "Read from stdin and embed the content as context for the AI. Pipe something into "
                        "this prompt to include it in the AI context.",
      .render_help_fn = &render_help_stdin,
      .step_fn        = &execute_stdin,
      .category       = dana::tool_category::core,
    });

} // namespace dana
