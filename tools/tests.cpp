#include "../runtime/tool_descriptor.hpp"

constexpr std::string_view prompt = R"PROMPT(Review this code and identify the highest-value missing tests.
Focus on edge cases, regressions, error handling, boundary conditions, invalid input, and behavior that looks easy to break.
Propose a minimal but effective test plan first, then provide a git diff that adds or updates the tests.
Prefer the smallest practical diff that materially improves confidence.

)PROMPT";

constexpr std::string_view summary = R"PROMPT(Review this code and identify the highest-value missing tests.)PROMPT";

DANA_TOOL({
  .name           = "tests",
  .summary        = summary,
  .render_help_fn = summary | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
