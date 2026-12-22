#include "../runtime/basic_context.hpp"
#include "../runtime/tool_descriptor.hpp"

constexpr std::string_view prompt =
  R"PROMPT(Act as an expert prompt engineer. Review the provided prompt(s) or instructions below.
Your goal is to optimize the input to create a clearer, more effective, and more robust prompt for an AI assistant.

Provide:
1. A brief critique of the original prompt (identifying ambiguities, missing context, or structural issues).
2. A checklist of the specific improvements made.
3. The completely rewritten, optimized prompt enclosed in a markdown code block so it can be easily copied.

Here is the input to optimize:

)PROMPT";

constexpr std::string_view summary = R"PROMPT(Ask the AI to analyze and improve an input prompt.)PROMPT";

DANA_TOOL({
  .name           = "optimize-prompt",
  .summary        = summary,
  .render_help_fn = summary | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
