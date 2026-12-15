#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <string>

namespace dana {

    static void execute_stdin(view const& v, result& r) {
        auto head_lines = head_lines_or_throw(v);

        // bash's `if ! embed_stdin` branch: no piped stdin is a hard error.
        if (!in_of(v).piped()) {
            throw soft_error{"prompt stdin: No input. Pipe something to stdin.\n"};
        }

        r.out = embed_stdin(in_of(v).text(), head_lines);
        in_of(v).spend();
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
      .execute_fn     = &execute_stdin,
      .render_help_fn = &render_help_stdin,
      .category       = dana::tool_category::core,
    });

} // namespace dana
