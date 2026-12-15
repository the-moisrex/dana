#include "../runtime/tool_registry.hpp"

#include <string>

namespace dana {

    static void execute_farsi([[maybe_unused]] view const& v, result& r) {
        r.out = "Translate to Farsi; no explanations, no comments, no extra text, just the translation.\n\n";
    }

    static void render_help_farsi(std::ostream& os) {
        os << R"EOF(Usage: prompt farsi [--head N]
       some-command | prompt farsi [--head N]

Translate to Farsi.

Options:
  --head N   Keep only the first N lines of the embedded context
)EOF";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "farsi",
      .summary        = "Translate to Farsi.",
      .execute_fn     = &execute_farsi,
      .render_help_fn = &render_help_farsi,
      .category       = dana::tool_category::other,
    });

} // namespace dana
