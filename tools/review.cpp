#include "../runtime/tool_descriptor.hpp"

constexpr std::string_view prompt = R"PROMPT(Review this code like a strong practical reviewer.
Prioritize bugs, behavioral regressions, risky assumptions, edge cases, maintainability problems, and missing tests.
List the most important findings first with short explanations, then provide a git diff for the most useful fixes.
If there are no major issues, say that clearly and still suggest a small safe improvement as a git diff if one is worthwhile.

)PROMPT";

constexpr std::string_view summary = R"PROMPT(Review this code like a strong practical reviewer.)PROMPT";

DANA_TOOL({
  .name           = "review",
  .summary        = summary,
  .render_help_fn = summary | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
