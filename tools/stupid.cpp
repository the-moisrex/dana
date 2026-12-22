#include "../runtime/tool_descriptor.hpp"


constexpr std::string_view prompt = R"PROMPT(Find the stupid mistakes in this code.
Focus on obvious bugs, wrong assumptions, copy-paste errors, bad edge cases, misleading names, missing checks, and anything else that would make an experienced reviewer say 'well that was silly'.
Be blunt but useful. List each issue with a short explanation and the smallest practical fix.
At the end, suggest small git patches.

)PROMPT";

constexpr std::string_view help = "Find the stupid mistakes in this code.";

// This file is the prompt: it implements it and registers it at static-init time
// (no central list — see sdk/tool_registry.hpp).
DANA_TOOL({
  .name           = "stupid",
  .summary        = help,
  .render_help_fn = help | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
