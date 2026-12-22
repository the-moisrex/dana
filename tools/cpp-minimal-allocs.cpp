#include "../runtime/tool_descriptor.hpp"

namespace dana {

    constexpr std::string_view prompt =
      R"PROMPT(Reduce the number of heap allocations in this code to the practical minimum.
Rewrite each allocation site so it is either eliminated or amortised:
- reserve containers and strings once up front instead of growing them;
- reuse buffers instead of allocating fresh ones per iteration or call;
- pass std::string_view / std::span and take arguments by reference instead of copying;
- prefer move semantics and in-place construction over temporaries;
- prefer stack or fixed-capacity storage where the bounds are known.

Keep observable behaviour identical. Return the answer primarily as a git diff
that can be applied directly; prefer minimal, surgical changes.

)PROMPT";

    constexpr std::string_view summary = "Ask the AI to rewrite this code to use as few heap allocations as possible.";

    DANA_TOOL({
      .name           = "cpp.minimal-allocations",
      .summary        = summary,
      .render_help_fn = summary | dana::as_prompt,
      .step_fn        = prompt | dana::as_prompt,
      .category       = dana::tool_category::code,
    });

} // namespace dana
