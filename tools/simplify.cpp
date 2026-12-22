#include "../runtime/args.hpp"
#include "../runtime/tool_descriptor.hpp"

constexpr std::string_view prompt = R"PROMPT(Simplify the code while preserving its existing behavior.
Look for unnecessary complexity, duplication, and opportunities to make the code easier to read and maintain.
Explain the key simplifications.
)PROMPT";

constexpr std::string_view help = "Simplify code while preserving its existing behavior and public interfaces.";

DANA_TOOL({
  .name           = "simplify",
  .summary        = help,
  .render_help_fn = help | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
