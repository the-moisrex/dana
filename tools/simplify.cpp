#include "../runtime/args.hpp"
#include "../runtime/tool_registry.hpp"

#include <string>
#include <string_view>

namespace dana {

    static void execute_simplify([[maybe_unused]] dana::view const& v, dana::result& r) {
        r.out = R"PROMPT(Simplify the code while preserving its existing behavior.
Look for unnecessary complexity, duplication, and opportunities to make the code easier to read and maintain.
Explain the key simplifications.

)PROMPT";
    }

    static void render_help_simplify(std::ostream& os) {
        os << dana::file_usage_help("simplify") << R"EOF(
Simplify code while preserving its existing behavior and public interfaces.

Options:
)EOF" << dana::file_options_help("the embedded context");
    }

    DANA_TOOL({
      .name           = "simplify",
      .summary        = "Simplify code while preserving its existing behavior and public interfaces.",
      .execute_fn     = &execute_simplify,
      .render_help_fn = &render_help_simplify,
      .category       = dana::tool_category::code,
    });

} // namespace dana
