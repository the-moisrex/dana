#include "../core/strings.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <string>

namespace dana {

    namespace {

        static node_task note() {
            bool                          prepend = false;
            std::vector<std::string_view> notes;

            auto const args = context.args();
            for (auto const arg : args) {
                if (arg == "--prepend" || arg == "-p") {
                    prepend = true;
                } else {
                    notes.push_back(arg);
                }
            }

            std::string output;
            auto const& input = context.input();

            if (prepend) {
                for (auto const note_text : notes) {
                    output += std::string(note_text) + "\n\n";
                }
                // bash's `embed_stdin || true` prints a blank block for an empty
                // (but piped) stdin too — note.sh relies on that separator.
                if (input.piped()) {
                    output += embed_stdin(input.text(), std::nullopt);
                }
            } else {
                // bash's `embed_stdin || true` prints a blank block for an empty
                // (but piped) stdin too — note.sh relies on that separator.
                if (input.piped()) {
                    output += embed_stdin(input.text(), std::nullopt);
                }
                if (!notes.empty()) {
                    output += '\n';
                }
                for (auto const note_text : notes) {
                    output += std::string(note_text) + "\n\n";
                }
            }

            context.emit(output);
            co_await context.next();
        }

        constexpr std::string_view help_note = R"HELP(Usage: prompt note [--head N] [NOTE...]
       some-command | prompt note [--head N] [NOTE...]

Add a note to the prompt.

The note is placed after the embedded context by default; use --prepend
to place it before everything.

Options:
  --head N      Keep only the first N lines of the output
  --prepend|-p  Add before everything
)HELP";
    } // namespace

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "note",
      .summary        = "Add a note to the prompt.",
      .render_help_fn = help_note | dana::as_help,
      .step_fn        = &note,
      .category       = dana::tool_category::core,
    });

} // namespace dana
