#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>

namespace dana {

    static void execute_perf_impl(basic_context& v) {
        auto opts = file_options_or_throw(v);

        std::string output = R"PROMPT(Review this for performance issues.
Look for unnecessary allocations, wasteful copies, bad algorithms, blocking work, repeated parsing, excessive syscalls, poor data layout, and avoidable hot-path overhead.
Call out which issues matter most in practice, and provide a git diff for the smallest high-impact improvements.
Do not sacrifice correctness or readability for tiny wins.

)PROMPT";

        std::string error;
        auto        sources = collect_file_args(v);
        for (auto const& file : sources.files) {
            output += embed_file_block(file, opts, v.api_mode());
        }
        for (auto arg : sources.missing) {
            error += std::format("Warning: File not found or is not a regular file: {}\n", std::string(arg));
        }

        v.out()               = std::move(output);
        v.diagnostic_buffer() = std::move(error);
    }

    static node_task execute_perf(basic_context& ctx) {
        execute_perf_impl(ctx);
        co_return;
    }

    static void render_help_perf(std::ostream& os) {
        os << file_usage_help("perf") << R"EOF(
Review this for performance issues.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "perf",
      .summary        = "Review this for performance issues.",
      .render_help_fn = &render_help_perf,
      .step_fn        = &execute_perf,
      .category       = dana::tool_category::code,
    });

} // namespace dana
