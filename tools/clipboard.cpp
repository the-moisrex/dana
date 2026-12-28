#include "../core/clipboard.hpp"

#include "../core/strings.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/sink.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <cstddef>
#include <format>
#include <ostream>
#include <string>
#include <string_view>

namespace dana {

    constexpr std::string_view help_clipboard = R"HELP(Usage: prompt clipboard [paste] [--head N]
       prompt .clipboard paste [--head N]

Read from the clipboard and embed the content as context for the AI. The
optional `paste` subcommand is accepted for symmetry with `.c.p`.

To copy the accumulated chain context to the clipboard, use the sink `.c.c`.

Options:
  --head N   Keep only the first N lines of the embedded content

See also: `.c.p` pastes, and `.c.c` copies the chain context.
)HELP";
    constexpr std::string_view help_cp        = R"HELP(Usage: prompt .c.p [paste] [--head N]

Paste alias for `.clipboard`: read the clipboard and embed the content as
context for the AI.

Options:
  --head N   Keep only the first N lines of the embedded content

See also: `.c.c` copies the accumulated chain context.
)HELP";
    static std::string         render_help_cc();

    namespace {

        // Paste is a source: read the clipboard and embed it as context. `clipboard`
        // and its `.c.p` alias share this path; only `v.name` and the help differ.
        node_task run_paste(std::string_view help) {
            auto const head_lines = head_lines_or_throw();

            // An optional `paste` subcommand mirrors `.c.p`/`.c.c`. `copy` cannot run
            // here: a source prompt never receives the accumulated chain context, so
            // copying is the sink `.c.c`.
            for (std::size_t i = 0; i < context.args().size(); ++i) {
                std::string_view const arg = context.args()[i];
                if (arg == "--head") {
                    ++i; // value validated by head_lines_or_throw
                    continue;
                }
                if (arg == "paste") {
                    continue;
                }
                if (arg == "copy") {
                    throw usage_error{std::format(
                      "prompt {}: `copy` writes the chain context and runs as a sink; use `.c.c` instead\n{}",
                      context.name(),
                      std::string(help))};
                }
                throw usage_error{
                  std::format("prompt {}: unexpected argument: {}\n{}", context.name(), arg, std::string(help))};
            }

            // bash: content="$(clipboard_content)" — the command substitution strips
            // trailing newlines, so an all-whitespace clipboard reads as empty. Trim
            // both sides here too, so `--head N` counts real content lines rather than
            // the blank edges a terminal copy carries (the dispatcher trims the emitted
            // block the same way).
            std::string const content(dana::text::strip_newlines(clipboard_content(context.env())));
            if (content.empty()) {
                throw soft_error{std::format("prompt {}: Clipboard is empty or unavailable.\n", context.name())};
            }

            std::string const out = trim_context_nl(content, head_lines);
            co_yield out;
        }

    } // namespace

    static node_task execute_clipboard() {
        return run_paste(help_clipboard);
    }

    static node_task execute_cp() {
        return run_paste(help_cp);
    }

    // `.c.c` is a passthrough sink: it writes the accumulated chain context to the
    // system clipboard and leaves the context unchanged, so it can sit before
    // another sink such as `.chat.grok`.
    static node_task execute_cc() {
        if (!context.args().empty()) {
            throw usage_error{std::format("prompt c.c: does not take arguments\n{}", render_help_cc())};
        }

        // --head (and the other sink flags) are dispatcher-owned: the context this
        // sink receives is already trimmed. The bytes are copied verbatim.
        std::string const content(context.text());
        if (content.empty()) {
            throw soft_error{"prompt c.c: no chain context to copy\n"};
        }
        if (!dana::clipboard::copy(content)) {
            throw soft_error{"prompt c.c: could not copy to the clipboard\n"};
        }

        // No stdout, so the dispatcher treats it as a passthrough tap and keeps the
        // context (and any failure taint) for later segments.
        context.set_no_clipboard(true);

        co_return;
    }

    static std::string render_help_cc() {
        std::string out;
        out += R"EOF(Usage: prompt <other prompts...> .c.c [--head N]

Copy the accumulated chain context to the system clipboard. The sink is a
passthrough: it writes the clipboard and leaves the chain context unchanged, so
it can sit before another sink such as `.chat.grok`.

The copied text is the same sanitized context an AI sink would receive,
including --head trimming and the redaction legend when applicable.

Examples:
  prompt .note "remember this" .c.c
  prompt .tse khodro .tse.analyze .c.c
  prompt .files a.cpp .extract .c.c

)EOF";
        out += render_sink_help();
        out += "\nSee also: `.c.p` / `.clipboard` paste from the clipboard.\n";
        return out;
    }

    std::string clipboard_title(tool_title_context const&) {
        return "Clipboard";
    }

    std::string copy_clipboard_title(tool_title_context const&) {
        return "Copy to clipboard";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "clipboard",
      .summary        = "Read from the clipboard and embed the content as context for the AI.",
      .render_help_fn = help_clipboard | dana::as_help,
      .step_fn        = &execute_clipboard,
      .title_fn       = &clipboard_title,
      .category       = dana::tool_category::core,
      .required       = access::clipboard_read,
    });

    // `.c.p` is the short paste alias; it reuses the same executor.
    DANA_TOOL({
      .name           = "c.p",
      .summary        = "Paste alias for `.clipboard`: read the clipboard and embed the content as context.",
      .render_help_fn = help_cp | dana::as_help,
      .step_fn        = &execute_cp,
      .title_fn       = &clipboard_title,
      .category       = dana::tool_category::core,
      .required       = access::clipboard_read,
    });

    // `.c.c` is the copy sink: the chain context goes to the clipboard unchanged.
    DANA_TOOL({
      .name    = "c.c",
      .summary = "Copy the accumulated chain context to the system clipboard, then pass the context through unchanged.",
      .render_help_fn = &render_help_cc,
      .step_fn        = &execute_cc,
      .role           = chain_role::sink,
      .title_fn       = &copy_clipboard_title,
      .stream_output  = false,
      .category       = dana::tool_category::core,
      .required       = access::clipboard_write,
    });

} // namespace dana
