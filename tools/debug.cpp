#include "../runtime/basic_context.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/signals.hpp"
#include "../runtime/tool_descriptor.hpp"

namespace dana {

    namespace {
        void declare_debug(declaration& d) {
            if (!prior_of(d).get(fact_keys::mode)) {
                declared_of(d).set(fact_keys::mode, signals::to_string(signals::intent::debug));
            }
        }
    } // namespace

    constexpr std::string_view prompt =
      R"PROMPT(You are an expert debugger across all programming languages and runtimes.
Analyze the provided code, error messages, stack traces, or logs and identify the root cause of the issue.

Approach:
1. Identify the language, runtime, and environment from the context.
2. Trace the error from its symptom back to its origin.
3. Explain the root cause clearly and concisely.
4. Provide the smallest useful fix as a git diff.
5. If the issue is ambiguous, list the most likely causes ranked by probability.

Focus on:
- Actual bugs, not style issues
- The first actionable fix rather than a list of everything wrong
- Edge cases that could cause intermittent failures
- Environmental issues (missing deps, wrong versions, path problems)
- Race conditions, resource leaks, and off-by-one errors

)PROMPT";

    constexpr std::string_view summary =
      R"PROMPT(General-purpose multi-language debugging prompt. Analyzes error messages, stack traces, or suspicious code and identifies the root cause.)PROMPT";

    DANA_TOOL({
      .name           = "debug",
      .summary        = summary,
      .render_help_fn = summary | dana::as_prompt,
      .step_fn        = prompt | dana::as_prompt,
      .declare        = &declare_debug,
      .category       = dana::tool_category::code,
    });

} // namespace dana
