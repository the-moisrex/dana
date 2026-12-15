#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace dana {

    static void execute_review(view const& v, result& r) {
        auto opts = file_options_or_throw(v);

        std::string output  = R"PROMPT(Review this code like a strong practical reviewer.
Prioritize bugs, behavioral regressions, risky assumptions, edge cases, maintainability problems, and missing tests.
List the most important findings first with short explanations, then provide a git diff for the most useful fixes.
If there are no major issues, say that clearly and still suggest a small safe improvement as a git diff if one is worthwhile.
)PROMPT";
        output             += '\n';

        std::string error;
        auto        sources = collect_file_args(v);
        for (auto const& file : sources.files) {
            output += std::format("File: {}\n\n```{}\n", file.filename().string(), infer_lang(file));
            output += number_lines(trim_context_nl(read_file(file), opts.head_lines), opts.numbered);
            output += "```\n\n";
        }
        warn_missing_files(error, sources.missing);

        r.out = std::move(output);
        r.err = std::move(error);
    }

    static void render_help_review(std::ostream& os) {
        os << file_usage_help("review") << R"EOF(
Review this code like a strong practical reviewer.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "review",
      .summary        = "Review this code like a strong practical reviewer.",
      .execute_fn     = &execute_review,
      .render_help_fn = &render_help_review,
      .category       = dana::tool_category::code,
    });

} // namespace dana
