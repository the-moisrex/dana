#include "../runtime/tool_descriptor.hpp"

constexpr std::string_view prompt =
  R"PROMPT(Analyze the code below and find opportunities to move if statements outside of for/while loops.
Focus on conditions that are loop-invariant: the condition's result does not change across iterations.
For each opportunity:
  1. Explain why the condition is invariant (what makes it safe to hoist).
  2. Provide a git diff showing the refactored code.
  3. Note any caveats (readability trade-offs, cases where hoisting is invalid).
Do not hoist conditions that depend on the loop variable or mutate state inside the loop.

)PROMPT";

constexpr std::string_view summary = R"PROMPT(Hoist invariant if statements out of loops for performance.)PROMPT";

DANA_TOOL({
  .name           = "hoist-if",
  .summary        = summary,
  .render_help_fn = summary | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
