#include "../runtime/tool_descriptor.hpp"

constexpr std::string_view prompt = R"PROMPT(Explain this clearly and concretely.
Describe what it does, how the parts fit together, key control flow, important assumptions, and likely failure points.
If useful, finish with a small git diff that improves readability through naming, structure, or comments.

)PROMPT";

constexpr std::string_view summary = R"PROMPT(Explain this clearly and concretely.)PROMPT";

DANA_TOOL({
  .name           = "explain",
  .summary        = summary,
  .render_help_fn = summary | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
