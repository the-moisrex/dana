#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>

namespace dana {

    static void execute_comments_impl(basic_context& v) {
        auto opts = file_options_or_throw(v);

        std::string output = R"PROMPT(Improve the comments and inline documentation here.
Add only high-value comments, docstrings, or usage notes where they genuinely help understanding.
Avoid noisy commentary. Explain tricky behavior, assumptions, contracts, and non-obvious reasoning.
Provide the result as a git diff.

)PROMPT";

        std::string error;
        auto        sources = collect_file_args(v);
        for (auto const& file : sources.files) {
            output += embed_file_block(file, opts, v.api_mode());
        }
        for (auto arg : sources.missing) {
            error += std::format("Warning: File not found: {}\n", std::string(arg));
        }

        v.out()               = std::move(output);
        v.diagnostic_buffer() = std::move(error);
    }

    static node_task execute_comments(basic_context& ctx) {
        execute_comments_impl(ctx);
        co_return;
    }

    static void render_help_comments(std::ostream& os) {
        os << file_usage_help("comments") << R"EOF(
Improve the comments and inline documentation here.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "comments",
      .summary        = "Improve the comments and inline documentation here.",
      .render_help_fn = &render_help_comments,
      .step_fn        = &execute_comments,
      .category       = dana::tool_category::code,
    });

} // namespace dana
