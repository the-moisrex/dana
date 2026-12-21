#include "../runtime/tool_registry.hpp"

#include <ostream>

namespace dana {

    constexpr std::string_view prompt =
      R"PROMPT(Add comprehensive docstrings to all functions, classes, and methods in the code in the prompt.
Ensure the docstrings clearly describe:
1. The overall purpose and behavior.
2. The parameters (including their expected types).
3. The return values (and types).
4. Any exceptions or errors that might be raised.
5. Don't explain trivial or add useless information.
Adhere to standard documentation conventions for the specific language if they exist (e.g., PEP 257/Google style for Python, JSDoc for JavaScript/TypeScript, JavaDoc for Java).
Return the updated code with the newly added docstrings or write a patch file.
)PROMPT";

    constexpr std::string_view help_docstring = R"HELP(Usage: prompt docstring

Asks the AI to add or improve docstrings for functions, classes, and methods in the code in the prompt. This prompt carries no data and takes no arguments: chain it after a file prompt, e.g. `prompt .files a.cpp .docstring`.
)HELP";

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "docstring",
      .summary        = "Asks the AI to add or improve docstrings for functions, classes, and methods in "
                        "the code in the prompt. This prompt carries no data and takes no arguments: chain "
                        "it after a file prompt, e.g. `prompt .files a.cpp .docstring`.",
      .render_help_fn = help_docstring | dana::as_prompt,
      .step_fn        = prompt | dana::as_prompt,
      .category       = dana::tool_category::code,
    });

} // namespace dana
