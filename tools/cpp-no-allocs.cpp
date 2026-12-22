#include "../runtime/tool_descriptor.hpp"

namespace dana {

    constexpr std::string_view prompt =
      R"PROMPT(Rewrite this code so it performs no heap allocations at all. Every container,
buffer, and string that currently allocates must become one of:
- a fixed-capacity stack type (e.g. std::array or an inline/preallocated buffer);
- an object-embedded, non-allocating container;
- caller-supplied storage passed by reference (std::span, out-parameters).

If a code path genuinely cannot avoid allocating (truly dynamic size, an API
forced to return a heap object, etc.), replace it with a non-allocating
interface — accept a caller-owned buffer, return a span over caller storage —
and note the constraint in a short comment rather than silently leaving an
allocation in place.

Keep observable behaviour identical. Return the answer primarily as a git diff
that can be applied directly; prefer minimal, surgical changes.

)PROMPT";

    constexpr std::string_view summary = "Ask the AI to rewrite this code so it performs no heap allocations.";

    DANA_TOOL({
      .name           = "cpp.no-allocations",
      .summary        = summary,
      .render_help_fn = summary | dana::as_prompt,
      .step_fn        = prompt | dana::as_prompt,
      .category       = dana::tool_category::code,
    });

} // namespace dana
