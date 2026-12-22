#include "../runtime/tool_descriptor.hpp"

constexpr std::string_view prompt = R"PROMPT(Review this API design.
Look for confusing names, inconsistent behavior, unclear contracts, weak validation, awkward call sites, leaky abstractions, and backward-compatibility risks.
Suggest the smallest meaningful API improvements, explain the tradeoffs briefly, and provide a git diff for the recommended changes.

)PROMPT";

constexpr std::string_view summary = R"PROMPT(Review this API design.)PROMPT";

DANA_TOOL({
  .name           = "api",
  .summary        = summary,
  .render_help_fn = summary | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
