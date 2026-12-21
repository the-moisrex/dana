#include "../runtime/tool_registry.hpp"

#include <ostream>

namespace dana {

    constexpr std::string_view prompt =
      "Translate to English; no explanations, no comments, no extra text, "
      "just the translation.\n\n";

    static void render_help_english(std::ostream& os) {
        os << R"EOF(Usage: prompt english [--head N]
       some-command | prompt english [--head N]

Translate to English.

Options:
  --head N   Keep only the first N lines of the embedded context
)EOF";
    }

    // This file is the prompt: it implements it and registers it at static-init
    // time (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "english",
      .summary        = "Translate to English.",
      .render_help_fn = &render_help_english,
      .step_fn        = prompt | dana::as_prompt,
      .category       = dana::tool_category::other,
    });

} // namespace dana
