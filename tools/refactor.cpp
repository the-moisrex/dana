#include "../runtime/tool_descriptor.hpp"

constexpr std::string_view prompt = R"PROMPT(Refactor this while preserving behavior.
Focus on clarity, structure, duplication removal, naming, cohesion, and simplifying control flow without changing the intended behavior.
Briefly explain the refactor plan, then provide a git diff for the recommended changes.
Keep the diff as small and safe as possible.

)PROMPT";

constexpr std::string_view summary = R"PROMPT(Refactor this while preserving behavior.)PROMPT";

DANA_TOOL({
  .name           = "refactor",
  .summary        = summary,
  .render_help_fn = summary | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
