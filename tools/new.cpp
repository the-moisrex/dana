#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_descriptor.hpp"
#include "tool_assets.hpp"

#include <filesystem>
#include <string>
#include <string_view>

namespace {

    using dana::context;
    using dana::file_options_or_throw;
    using dana::positional_args;
    using dana::resolve_input_file;

    // The fenced-block form the native tools use for embedded context.
    std::string embed_text(
      std::string_view           content,
      std::string_view           lang,
      std::string_view           label,
      std::optional<std::size_t> head_lines,
      bool                       numbered = false,
      bool                       api_mode = false) {
        std::string const header = std::format("File: {}\n", std::string(label));
        std::string const body =
          dana::fenced_file_body(lang, dana::number_lines(dana::trim_context_nl(content, head_lines), numbered));
        return dana::render_file_block(label, header, body, {}, api_mode);
    }

    std::string embed_block(std::filesystem::path const& path, dana::file_options opts, bool api_mode) {
        if (!std::filesystem::is_regular_file(path)) {
            return {};
        }
        return embed_text(
          dana::read_file(path),
          dana::infer_lang(path),
          path.filename().string(),
          opts.head_lines,
          opts.numbered,
          api_mode);
    }

    dana::node_task execute_new() {
        auto const opts = file_options_or_throw();

        std::string output;
        if (context.input().piped()) {
            std::string content(context.input().text());
            while (!content.empty() && content.back() == '\n') {
                content.pop_back();
            }
            if (!content.empty()) {
                output += content + "\n\n";
            }
        }

        output += R"NEWTEXT(Write a new native (C++) tool for the tool dispatcher in `tools/`.

Goal:
Create a complete, ready-to-use implementation in `tools/<name>.cpp` that generates an AI prompt.
The dispatcher in `tools/` implements one file per tool; match the style, structure, and helpers of the tools already there.

Requirements for the generated tool:
- Implement `static dana::node_task execute_<name>()` (a `node_task` that emits typed output events) and `static std::string render_help_<name>()`, then register the tool at the end of the file:
    DANA_TOOL({
        .name = "<name>",
        .summary = "<summary>",
        .render_help_fn = &render_help_<name>,
        .step_fn = &execute_<name>,
    });
  CMake globs tools/*.cpp, so the file registers itself and no other file changes.
- "<summary>" is the first paragraph of render_help_<name>'s help (verbatim), and it is what `prompt list` prints; it must read as a complete standalone summary.
- The tool is invoked as `prompt <name> ...`, so the help's Usage line must say `Usage: prompt <name>`.
- The ambient `dana::context` proxy is the invocation state (`context.args()`, `context.input().text()`, `context.env().git_root`/`context.env().exe_path`, `context.text()` (the chain context when this tool is a sink) and `context.prior()` (facts earlier segments declared or published)). The dispatcher binds it around every resume boundary; nodes take no `basic_context&` parameter. Mutate chain state only through the direct context operations (`context.append_context`, `context.replace_context`, `context.clear`).
- Write output through the context: `co_yield chunk` / `context.emit(...)` / `context.out()` for stdout (sanitised, piped onward and copied to the clipboard), `co_yield dana::err(chunk)` / `context.write_stderr(...)` / `context.err()` for stderr (the exit status stays 0). Call `context.set_no_clipboard(true)` to opt this output out of the clipboard.
DANA_TOOL({
    .name = ...,
    .files = file_effect::embeds,
});` so the dispatcher runs a batch containing it in argv order. `--no-dedup` (parsed by `file_options`) bypasses the skip for a continuation read.
- To tell later segments something, publish facts on the context: `context.published().set(key, value)`, with the key spelled as a `dana::keys::` constant when one exists. Sibling tools that must agree before they fork (like the `tse` family's instrument) also register a cheap `declare_fn` that publishes argv-derived facts; see `facts.hpp`/`stage.hpp` below.
- Report failures by throwing usage_error (exit 2) or soft_error (exit 1) with a message ending in a newline; never call std::exit and never return a non-zero status directly. A segment may run in parallel with unrelated siblings in a forked child: it must not assume it is alone or that it runs first.
- Accept `--head N`, the value-less `--num`/`--numbered` and `--no-dedup` with file_options_or_throw(); pass the returned file_options to the embedding helpers (embed_file_block, or number_lines + trim_context_nl + infer_lang) so --num prefixes each embedded line with its line number; split the file arguments with collect_file_args() (or positional_args() when each token needs custom handling) and embed stdin with embed_stdin(context.input().text(), opts.head_lines) when context.input().piped().
- Render the help from the shared pieces: file_usage_help("<name>"[, tail, pipe, prefix]) for the usage lines and file_options_help("<what>"[, show_help]) for the --head/--num options, so they stay consistent with the other file tools.
- Locate repository tools with dana::fs::bin_tool and run subprocesses with dana::process::command / run_command (argv arrays, no shell quoting).
- Optional shell completion: a tool that knows its own operands can register a fifth argument, a `completion_fn` (`void complete_<name>(dana::completion_request const&, std::ostream&)`), and print `value<TAB>description` candidates for `prompt <name> --complete <prefix> [args...]`. Flags are completed automatically from the help's Options block, so the callback only adds positional/flag-value candidates (see completion.hpp below).
- Keep the tool focused, minimal, and consistent with the tools already in tools/.
- Do not invent SDK helpers that are not in the references embedded below.

If a task description appears above or below, implement exactly that tool behaviour.
If extra reference files are provided, treat them as examples or domain context for the new tool.

Return:
1. A short explanation of the design choices.
2. The full contents of `tools/<name>.cpp`.
3. The <name> you chose and one or two example invocations.
)NEWTEXT";

        for (auto const& asset : dana::tool_assets::assets) {
            output += embed_text(asset.text, asset.lang, asset.label, opts.head_lines, false, context.api_mode());
        }

        std::string error;
        for (auto const& wanted : positional_args()) {
            std::filesystem::path resolved;
            if (auto found = resolve_input_file(context.env(), wanted)) {
                resolved = *found;
            }
            if (!resolved.empty() && std::filesystem::is_regular_file(resolved)) {
                output += embed_block(resolved, opts, context.api_mode());
            } else if (std::filesystem::is_regular_file(std::filesystem::path(wanted))) {
                output += embed_block(std::filesystem::path(wanted), opts, context.api_mode());
            } else {
                error += std::format("Warning: File not found or is not a regular file: {}\n", std::string(wanted));
            }
        }

        context.diagnostic_buffer() = std::move(error);
        co_yield output;
    }

    std::string render_help_new() {
        std::string out;
        out += dana::file_usage_help("new", "[FILE...]", "echo \"what the tool should do\"");
        out += R"EOF(
Builds a prompt that asks an AI to write a new native (C++) tool for the `tools/` dispatcher following its conventions.

Always embeds the SDK headers and an example tool so the AI has enough
context to generate a good, consistent tool.

Provide the desired tool behavior on stdin and/or extra reference
files as arguments.

Options:
)EOF";
        out += dana::file_options_help("each embedded context file");
        return out;
    }

    // This file is the tool: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "new",
      .summary        = "Builds a prompt that asks an AI to write a new native (C++) tool "
                        "for the `tools/` dispatcher following its conventions.",
      .render_help_fn = &render_help_new,
      .step_fn        = &execute_new,
      .category       = dana::tool_category::code,
    });

} // namespace
