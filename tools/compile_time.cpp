#include "../runtime/tool_descriptor.hpp"

constexpr std::string_view prompt = R"PROMPT(Review this C++ code and identify easy fixes to reduce compile time.
Look for:
- Unnecessary `#include` directives that can be removed.
- Opportunities to replace `#include` with forward declarations.
- Inline functions or templates in headers that can be moved to source (.cpp) files.
- Template bloat or opportunities for explicit template instantiation.
- Expensive headers (e.g., `<iostream>`, `<regex>`, `<windows.h>`) included in header files instead of source files.
- Moving compile time constants inside a dependent templated out of that dependency.
- Reducing coupling of templated arguments.
- Minimizing template arguments and not packing unnecessary arguments.

Call out which issues matter most in practice, and provide a git diff for the high-impact, easy-to-implement improvements.
Do not sacrifice correctness or introduce severe runtime performance regressions for minor compile-time wins.

)PROMPT";

constexpr std::string_view summary = R"PROMPT(Review C++ code for opportunities to reduce compile time.)PROMPT";

DANA_TOOL({
  .name           = "compile-time",
  .summary        = summary,
  .render_help_fn = summary | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
