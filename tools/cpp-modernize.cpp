#include "../runtime/args.hpp"
#include "../runtime/tool_registry.hpp"

#include <string>
#include <string_view>

namespace dana {

    static void execute_cpp_modernize([[maybe_unused]] view const& v, result& r) {
        r.out = R"PROMPT(Modernize this C++ code to the C++ Core Guidelines and C++26.
Use constexpr and consteval where they preserve behaviour, and concepts to constrain templates instead of SFINAE or enable_if.
Prefer structured bindings, ranges, std::span, std::string_view, designated initializers, if constexpr, fold expressions, std::format, std::optional, std::variant, std::expected, std::bit_cast, std::to_underlying, and std::ssize over their older spellings.
Annotate hot and cold branches with [[likely]] and [[unlikely]] when the profile justifies it.
Replace raw ownership and index-based loops with RAII, ranges, and algorithms where that makes the intent clearer.
Keep semantics identical unless a change fixes a documented defect; list every non-mechanical change and why it is safe.
Answer with the modernized code in full, one fenced block per file, followed by a short rationale per non-trivial change.

)PROMPT";
    }

    static void render_help_cpp_modernize(std::ostream& os) {
        os << file_usage_help("cpp.modernize") << R"EOF(
Modernize this C++ code to the C++ Core Guidelines and C++26.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "cpp.modernize",
      .summary        = "Modernize this C++ code to the C++ Core Guidelines and C++26.",
      .execute_fn     = &execute_cpp_modernize,
      .render_help_fn = &render_help_cpp_modernize,
      .category       = dana::tool_category::code,
    });

} // namespace dana
