#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace dana {

    static void execute_refactor(view const& v, result& r) {
        auto opts = file_options_or_throw(v);

        std::string output = R"PROMPT(Refactor this while preserving behavior.
Focus on clarity, structure, duplication removal, naming, cohesion, and simplifying control flow without changing the intended behavior.
Briefly explain the refactor plan, then provide a git diff for the recommended changes.
Keep the diff as small and safe as possible.

)PROMPT";

        std::string error;
        auto        sources = collect_file_args(v);
        for (auto const& file : sources.files) {
            output += std::format("File: {}\n\n```{}\n", file.filename().string(), infer_lang(file));
            output += number_lines(trim_context_nl(read_file(file), opts.head_lines), opts.numbered);
            output += "\n```\n\n";
        }
        for (auto arg : sources.missing) {
            error += "Warning: File '" + std::string(arg) +
                     "' not found or is not a "
                     "regular file.\n";
        }

        r.out = std::move(output);
        r.err = std::move(error);
    }

    static void render_help_refactor(std::ostream& os) {
        os << file_usage_help("refactor") << R"EOF(
Refactor this while preserving behavior.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "refactor",
      .summary        = "Refactor this while preserving behavior.",
      .execute_fn     = &execute_refactor,
      .render_help_fn = &render_help_refactor,
      .category       = dana::tool_category::code,
    });

} // namespace dana
