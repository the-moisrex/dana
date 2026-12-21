#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace dana {

    static void execute_stupid_impl(basic_context& v) {
        auto const opts = file_options_or_throw(v);

        std::string output = R"PROMPT(Find the stupid mistakes in this code.
Focus on obvious bugs, wrong assumptions, copy-paste errors, bad edge cases, misleading names, missing checks, and anything else that would make an experienced reviewer say 'well that was silly'.
Be blunt but useful. List each issue with a short explanation and the smallest practical fix.
At the end, suggest small git patches.

)PROMPT";

        std::string error;
        auto const  sources = collect_file_args(v);
        for (auto const& file : sources.files) {
            output += embed_file_block(file, opts, v.api_mode());
        }
        warn_missing_files(error, sources.missing);

        v.out()               = std::move(output);
        v.diagnostic_buffer() = std::move(error);
    }

    static node_task execute_stupid(basic_context& ctx) {
        execute_stupid_impl(ctx);
        co_return;
    }

    static void render_help_stupid(std::ostream& os) {
        os << file_usage_help("stupid") << R"EOF(
Find the stupid mistakes in this code.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "stupid",
      .summary        = "Find the stupid mistakes in this code.",
      .render_help_fn = &render_help_stupid,
      .step_fn        = &execute_stupid,
      .category       = dana::tool_category::code,
    });

} // namespace dana
