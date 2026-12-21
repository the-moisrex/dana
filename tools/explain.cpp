#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>

namespace dana {

    static void execute_explain_impl(basic_context& v) {
        auto opts = file_options_or_throw(v);

        std::string output  = R"PROMPT(Explain this clearly and concretely.
Describe what it does, how the parts fit together, key control flow, important assumptions, and likely failure points.
If useful, finish with a small git diff that improves readability through naming, structure, or comments.
)PROMPT";
        output             += '\n';

        std::string error;
        auto        sources = collect_file_args(v);
        for (auto const& file : sources.files) {
            output += embed_file_block(file, opts, v.api_mode());
        }
        for (auto arg : sources.missing) {
            error += std::format("Warning: File not found or is not a regular file - {}\n", std::string(arg));
        }

        v.out()               = std::move(output);
        v.diagnostic_buffer() = std::move(error);
    }

    static node_task execute_explain(basic_context& ctx) {
        execute_explain_impl(ctx);
        co_return;
    }

    static void render_help_explain(std::ostream& os) {
        os << file_usage_help("explain") << R"EOF(
Explain this clearly and concretely.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "explain",
      .summary        = "Explain this clearly and concretely.",
      .render_help_fn = &render_help_explain,
      .step_fn        = &execute_explain,
      .category       = dana::tool_category::code,
    });

} // namespace dana
