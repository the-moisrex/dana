#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>

namespace dana {

    static void execute_api_impl(basic_context& v) {
        auto opts = file_options_or_throw(v);

        std::string output  = R"PROMPT(Review this API design.
Look for confusing names, inconsistent behavior, unclear contracts, weak validation, awkward call sites, leaky abstractions, and backward-compatibility risks.
Suggest the smallest meaningful API improvements, explain the tradeoffs briefly, and provide a git diff for the recommended changes.
)PROMPT";
        output             += '\n';

        std::string error;
        auto        sources = collect_file_args(v);
        for (auto const& file : sources.files) {
            output += embed_file_block(file, opts, v.api_mode());
        }
        warn_missing_files(error, sources.missing);

        v.out()               = std::move(output);
        v.diagnostic_buffer() = std::move(error);
    }

    static node_task execute_api(basic_context& ctx) {
        execute_api_impl(ctx);
        co_return;
    }

    static void render_help_api(std::ostream& os) {
        os << file_usage_help("api") << R"EOF(
Review this API design.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "api",
      .summary        = "Review this API design.",
      .render_help_fn = &render_help_api,
      .step_fn        = &execute_api,
      .category       = dana::tool_category::code,
    });

} // namespace dana
