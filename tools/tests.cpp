#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace dana {

    static void execute_tests_impl(basic_context& v) {
        auto opts = file_options_or_throw(v);

        std::string output = R"PROMPT(Review this code and identify the highest-value missing tests.
Focus on edge cases, regressions, error handling, boundary conditions, invalid input, and behavior that looks easy to break.
Propose a minimal but effective test plan first, then provide a git diff that adds or updates the tests.
Prefer the smallest practical diff that materially improves confidence.

)PROMPT";

        std::string error;
        auto        sources = collect_file_args(v);
        for (auto const& file : sources.files) {
            output += embed_file_block(file, opts, v.api_mode());
        }
        for (auto arg : sources.missing) {
            error += "Warning: File '" + std::string(arg) +
                     "' not found or is not a "
                     "regular file.\n";
        }

        v.out()               = std::move(output);
        v.diagnostic_buffer() = std::move(error);
    }

    static node_task execute_tests(basic_context& ctx) {
        execute_tests_impl(ctx);
        co_return;
    }

    static void render_help_tests(std::ostream& os) {
        os << file_usage_help("tests") << R"EOF(
Review this code and identify the highest-value missing tests.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "tests",
      .summary        = "Review this code and identify the highest-value missing tests.",
      .render_help_fn = &render_help_tests,
      .step_fn        = &execute_tests,
      .category       = dana::tool_category::code,
    });

} // namespace dana
