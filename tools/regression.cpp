#include "../runtime/facts.hpp"
#include "../runtime/signals.hpp"
#include "../runtime/tool_descriptor.hpp"

namespace dana {

    namespace {
        void declare_regression(declaration& d) {
            if (!prior_of(d).get(fact_keys::mode)) {
                declared_of(d).set(fact_keys::mode, signals::to_string(signals::intent::review));
            }
        }
    } // namespace

    constexpr std::string_view prompt = R"PROMPT(Find regressions likely introduced by these changes.
Focus on behavioral changes that could break existing behavior: altered output, changed error handling, shifted edge-case handling, broken invariants, or removed guarantees.
For each suspected regression, state the concrete before/after behavior and the scenario that would reveal it.
Prefer high-signal findings over speculation; say plainly when no likely regression is visible.

)PROMPT";

    constexpr std::string_view summary = R"PROMPT(Find regressions likely introduced by these changes.)PROMPT";

    DANA_TOOL({
      .name           = "regression",
      .summary        = summary,
      .render_help_fn = summary | dana::as_prompt,
      .step_fn        = prompt | dana::as_prompt,
      .declare        = &declare_regression,
      .category       = dana::tool_category::code,
    });

} // namespace dana
