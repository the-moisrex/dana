#include "../runtime/tool_descriptor.hpp"

namespace dana {

    constexpr std::string_view prompt =
      "Translate to English; no explanations, no comments, no extra text, "
      "just the translation.\n\n";

    constexpr std::string_view summary = "Translate to English.";

    // This file is the prompt: it implements it and registers it at static-init
    // time (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "english",
      .summary        = summary,
      .render_help_fn = summary | dana::as_prompt,
      .step_fn        = prompt | dana::as_prompt,
      .category       = dana::tool_category::other,
    });

} // namespace dana
