#include "../runtime/tool_descriptor.hpp"

constexpr std::string_view prompt = R"PROMPT(Review this for security and safety issues.
Look for vulnerabilities, unsafe defaults, trust boundary mistakes, injection risks, missing validation, secrets exposure, privilege problems, dangerous file or process handling, and denial-of-service risks.
Also call out reliability or safety hazards that could cause data loss, corruption, crashes, or harmful behavior.
List findings by severity, explain the risk briefly, and suggest the smallest effective fix for each one.

)PROMPT";

constexpr std::string_view summary = R"PROMPT(Review this for security and safety issues.)PROMPT";

DANA_TOOL({
  .name           = "security",
  .summary        = summary,
  .render_help_fn = summary | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
