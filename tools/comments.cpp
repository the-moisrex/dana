#include "../runtime/tool_descriptor.hpp"

constexpr std::string_view prompt = R"PROMPT(Improve the comments and inline documentation here.
Add only high-value comments, docstrings, or usage notes where they genuinely help understanding.
Avoid noisy commentary. Explain tricky behavior, assumptions, contracts, and non-obvious reasoning.
Provide the result as a git diff.

)PROMPT";

constexpr std::string_view summary = R"PROMPT(Improve the comments and inline documentation here.)PROMPT";

DANA_TOOL({
  .name           = "comments",
  .summary        = summary,
  .render_help_fn = summary | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
