#include "../runtime/tool_descriptor.hpp"

constexpr std::string_view prompt = R"PROMPT(Review the symbols in this code and find bad names that should be renamed.
Focus on unclear, misleading, overly abbreviated, inconsistent, or non-idiomatic symbol names.
For each rename suggestion, provide the current name, the proposed new name, and the reason in a table.
Only suggest renames that materially improve readability or maintainability.
At the end, provide a git diff that applies the renames.
)PROMPT";

constexpr std::string_view summary = "Review the symbols in this code and find bad names that should be renamed.";

DANA_TOOL({
  .name           = "symbols",
  .summary        = summary,
  .render_help_fn = summary | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
