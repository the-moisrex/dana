#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <string>

namespace dana {

    static void execute_stdin_impl(basic_context& v) {
        auto head_lines = head_lines_or_throw(v);

        // bash's `if ! embed_stdin` branch: no piped stdin is a hard error.
        if (!v.input().piped()) {
            throw soft_error{"prompt stdin: No input. Pipe something to stdin.\n"};
        }

        v.out() = embed_stdin(v.input().text(), head_lines);
        v.input().spend();
    }

    static node_task execute_stdin(basic_context& ctx) {
        execute_stdin_impl(ctx);
        co_return;
    }

    static void render_help_stdin(std::ostream& os) {
        os << R"EOF(Usage: prompt stdin [--head N]

Read from stdin and embed the content as context for the AI.
Pipe something into this prompt to include it in the AI context.

Options:
  --head N   Keep only the first N lines of the embedded content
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
