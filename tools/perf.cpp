#include "../runtime/tool_descriptor.hpp"

constexpr std::string_view prompt = R"PROMPT(Review this for performance issues.
Look for unnecessary allocations, wasteful copies, bad algorithms, blocking work, repeated parsing, excessive syscalls, poor data layout, and avoidable hot-path overhead.
Call out which issues matter most in practice, and provide a git diff for the smallest high-impact improvements.
Do not sacrifice correctness or readability for tiny wins.

)PROMPT";

constexpr std::string_view summary = R"PROMPT(Review this for performance issues.)PROMPT";

DANA_TOOL({
  .name           = "perf",
  .summary        = summary,
  .render_help_fn = summary | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
