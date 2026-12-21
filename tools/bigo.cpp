#include "../runtime/tool_registry.hpp"

#include <ostream>

namespace dana {

    constexpr std::string_view prompt =
      R"PROMPT(Calculate the Big O notation for the time and space complexity of the algorithms in the prompt.
Provide a clear step-by-step breakdown of your reasoning.
Explicitly define what any variables (e.g., N, M, V, E) represent in the context of the inputs.
If there are multiple functions or methods, analyze each one individually.
ALWAYS format your Big O notations using math delimiters, such as \mathcal{O}(N) or \mathcal{O}(N \log N).
)PROMPT";

    static void render_help_bigo(std::ostream& os) {
        os << R"EOF(Usage: prompt bigo

Asks the AI to calculate the Big O time and space complexity of the algorithms in the prompt. This prompt carries no data and takes no arguments: chain it after a file prompt, e.g. `prompt .files a.cpp .bigo`.
)EOF";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "bigo",
      .summary        = "Asks the AI to calculate the Big O time and space complexity of the algorithms in "
                        "the prompt. This prompt carries no data and takes no arguments: chain it after a "
                        "file prompt, e.g. `prompt .files a.cpp .bigo`.",
      .render_help_fn = &render_help_bigo,
      .step_fn        = prompt | dana::as_prompt,
      .category       = dana::tool_category::code,
    });

} // namespace dana
