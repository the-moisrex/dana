#include "../core/strings.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <string>

namespace dana {

    static node_task note(basic_context& ctx) {
        bool                          prepend = false;
        std::vector<std::string_view> notes;

        auto const args = ctx.args();
        for (std::size_t i = 0; i < args.size(); ++i) {
            if (args[i] == "--prepend" || args[i] == "-p") {
                prepend = true;
            } else {
                notes.push_back(args[i]);
            }
        }

        std::string output;
        auto&       in = ctx.input();

        if (prepend) {
            for (auto note_text : notes) {
                output += std::string(note_text) + "\n\n";
            }
            // bash's `embed_stdin || true` prints a blank block for an empty
            // (but piped) stdin too — note.sh relies on that separator.
            if (in.piped()) {
                output += embed_stdin(in.text(), std::nullopt);
            }
        } else {
            // bash's `embed_stdin || true` prints a blank block for an empty
            // (but piped) stdin too — note.sh relies on that separator.
            if (in.piped()) {
                output += embed_stdin(in.text(), std::nullopt);
            }
            if (!notes.empty()) {
                output += '\n';
            }
            for (auto note_text : notes) {
                output += std::string(note_text) + "\n\n";
            }
        }

        ctx.emit(output);
        co_await ctx.next();
    }

    static void render_help_note(std::ostream& os) {
        os << R"EOF(Usage: prompt note [--head N] [NOTE...]
       some-command | prompt note [--head N] [NOTE...]

Add a note to the prompt.

The note is placed after the embedded context by default; use --prepend
to place it before everything.

Options:
  --head N      Keep only the first N lines of the output
  --prepend|-p  Add before everything
)EOF";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "note",
      .summary        = "Add a note to the prompt.",
      .render_help_fn = &render_help_note,
      .step_fn        = &note,
      .category       = dana::tool_category::core,
    });

} // namespace dana
