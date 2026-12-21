#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>

namespace dana {

    static void execute_symbols_impl(basic_context& v) {
        auto opts = file_options_or_throw(v);

        std::string output = R"PROMPT(Review the symbols in this code and find bad names that should be renamed.
Focus on unclear, misleading, overly abbreviated, inconsistent, or non-idiomatic symbol names.
For each rename suggestion, provide the current name, the proposed new name, and the reason in a table.
Only suggest renames that materially improve readability or maintainability.
)PROMPT";

        // symbols.sh tests $#, which is the script's whole argument list (bash's
        // parse_arguments shifts the function's own parameters, not the caller's
        // ones) — so even a bare `--head N` selects the "files" wording.
        if (!v.args().empty()) {
            output += "At the end, provide a git diff that applies the renames in the provided files.\n";
        } else {
            output += "At the end, provide a git diff that applies the renames.\n";
        }

        std::string error;
        auto const  sources = collect_file_args(v);
        for (auto const& file : sources.files) {
            auto const        name   = file.filename().string();
            std::string const header = std::format("File: {}\n", name);
            std::string const body   = fenced_file_body(
              infer_lang(file),
              number_lines(trim_context_nl(read_file(file), opts.head_lines), opts.numbered),
              true);
            output += render_file_block(name, header, body, {}, v.api_mode());
        }
        for (auto const arg : sources.missing) {
            error += std::format("Warning: File not found or is not a regular file: {}\n", std::string(arg));
        }

        v.out()               = std::move(output);
        v.diagnostic_buffer() = std::move(error);
    }

    static node_task execute_symbols(basic_context& ctx) {
        execute_symbols_impl(ctx);
        co_return;
    }

    static void render_help_symbols(std::ostream& os) {
        os << file_usage_help("symbols") << R"EOF(
Builds a prompt that reviews symbol names.
If file paths are given, it reads those files; otherwise it reads stdin.
Example: `prompt symbols $(fzf)`

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "symbols",
      .summary        = "Builds a prompt that reviews symbol names. If file paths are given, it reads those files; "
                        "otherwise it reads stdin. Example: `prompt symbols $(fzf)`",
      .render_help_fn = &render_help_symbols,
      .step_fn        = &execute_symbols,
      .category       = dana::tool_category::code,
    });

} // namespace dana
