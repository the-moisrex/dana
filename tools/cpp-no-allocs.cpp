#include "../runtime/args.hpp"
#include "../runtime/tool_registry.hpp"

#include <string>

namespace dana {

    static void execute_cpp_no_allocations_impl([[maybe_unused]] basic_context& v) {
        v.out() = R"PROMPT(Rewrite this code so it performs no heap allocations at all. Every container,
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
    }

    static node_task execute_cpp_no_allocations(basic_context& ctx) {
        execute_cpp_no_allocations_impl(ctx);
        co_return;
    }

    static void render_help_cpp_no_allocations(std::ostream& os) {
        os << file_usage_help("cpp.no-allocations") << R"EOF(
Ask the AI to rewrite this code so it performs no heap allocations.

Options:
)EOF" << file_options_help("the embedded context");
    }

    DANA_TOOL({
      .name           = "cpp.no-allocations",
      .summary        = "Ask the AI to rewrite this code so it performs no heap allocations.",
      .render_help_fn = &render_help_cpp_no_allocations,
      .step_fn        = &execute_cpp_no_allocations,
      .category       = dana::tool_category::code,
    });

} // namespace dana
