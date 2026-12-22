#include "../runtime/tool_descriptor.hpp"

constexpr std::string_view prompt = R"PROMPT(Review this code for backward-compatibility violations.

Flag changes that would break existing users, callers, clients, or persisted data, such as:
- Removed or renamed public APIs, symbols, types, or headers
- Changed signatures: parameter or return types, argument order, requiredness, defaults
- Behavior changes to existing functions without a compatibility shim or version gate
- Removed or repurposed CLI flags, environment variables, config keys, or file formats
- Changed on-disk or wire formats (serialization, schemas, protocols) without versioning
- Tightened input validation or changed error conditions downstream code may rely on
- Changed defaults that silently alter behavior

For each finding:
- Cite the file and line (or symbol) so it can be located
- Classify impact: breaking / dangerous / deprecation-worthy
- Suggest a compatibility-preserving alternative when one exists (deprecation shim, feature flag, versioned format)

Do not flag deliberate breaking changes that are already behind a version bump or an explicit
breaking-change mechanism; note them as intentional instead.

Report findings as a compact list, most severe first.

)PROMPT";

constexpr std::string_view summary = "Find places where the code violates backward-compatibility.";

DANA_TOOL({
  .name           = "compat",
  .summary        = summary,
  .render_help_fn = summary | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
