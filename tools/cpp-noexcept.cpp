#include "../runtime/tool_descriptor.hpp"

namespace dana {

    constexpr std::string_view summary = "Rewrite this C++ code to be truly noexcept where it reasonably can be.";

    constexpr std::string_view prompt =
      R"PROMPT(Make the following C++ code truly noexcept wherever it reasonably can be.

For each function, judge whether it can honestly promise not to throw. When it
can, rewrite it so it no longer has any throw site:

- Remove allocations entirely where you can: use std::array or fixed-capacity
  buffers instead of std::vector/std::string, keep data on the stack, pass
  scratch space in from the caller.
- A successful reserve() prevents later growth but can itself throw. Do not
  call it inside a noexcept function unless failure is caught and reported.
  Prefer caller-owned storage or a non-throwing allocation protocol that
  checks failure and returns a status to the caller.
- Replace library calls that may throw (throwing string/vector growth,
  std::stoi/std::stol, container operations that may reallocate, filesystem
  calls that throw, format/printf-style APIs that allocate) with their
  non-throwing counterpart, or check preconditions before the call and return
  an error code.
- Make as much of each function as possible pure: no allocations, no I/O, no
  global mutable state, no virtual calls that could throw, no locks that could
  throw, no exceptions from callbacks. Small pure helpers are the building
  blocks of noexcept functions.
- Keep any remaining throw site honest: if a function genuinely must throw,
  leave it alone and add a one-line comment explaining why (e.g. "may throw
  std::bad_alloc from the string copy").

Return the answer primarily as a git diff that can be applied directly. In each
touched function, annotate the declaration with `noexcept` where you justified
it. For every function you change, add a short bullet saying:
  - why it is now safely noexcept, and
  - what throw site was removed or made non-throwing.

Prefer minimal, surgical changes: do not restructure unrelated code, do not
touch functions that already are correctly noexcept, and do not weaken error
reporting — a failure must still be visible to the caller (return value, status
enum, assert, or a documented precondition).

)PROMPT";

    DANA_TOOL({
      .name           = "cpp.noexcept",
      .summary        = summary,
      .render_help_fn = summary | dana::as_prompt,
      .step_fn        = prompt | dana::as_prompt,
      .category       = dana::tool_category::code,
    });

} // namespace dana
