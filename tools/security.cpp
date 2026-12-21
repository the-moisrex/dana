#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>

namespace dana {

    static void execute_security_impl(basic_context& v) {
        auto opts = file_options_or_throw(v);

        std::string output  = R"PROMPT(Review this for security and safety issues.
Look for vulnerabilities, unsafe defaults, trust boundary mistakes, injection risks, missing validation, secrets exposure, privilege problems, dangerous file or process handling, and denial-of-service risks.
Also call out reliability or safety hazards that could cause data loss, corruption, crashes, or harmful behavior.
List findings by severity, explain the risk briefly, and suggest the smallest effective fix for each one.
)PROMPT";
        output             += '\n';

        std::string error;
        auto        sources = collect_file_args(v);
        for (auto const& file : sources.files) {
            output += embed_file_block(file, opts, v.api_mode());
        }
        for (auto arg : sources.missing) {
            error += std::format("Warning: File '{}' not found or is not a regular file.\n", std::string(arg));
        }

        v.out()               = std::move(output);
        v.diagnostic_buffer() = std::move(error);
    }

    static node_task execute_security(basic_context& ctx) {
        execute_security_impl(ctx);
        co_return;
    }

    static void render_help_security(std::ostream& os) {
        os << file_usage_help("security") << R"EOF(
Review this for security and safety issues.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "security",
      .summary        = "Review this for security and safety issues.",
      .render_help_fn = &render_help_security,
      .step_fn        = &execute_security,
      .category       = dana::tool_category::code,
    });

} // namespace dana
