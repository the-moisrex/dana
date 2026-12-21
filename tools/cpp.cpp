#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"
#include "core/strings.hpp"

#include <regex>
#include <string>

namespace dana {

    namespace {

        // Port of cpp.sh is_compiler_output: `grep -qiE` with these patterns, so the
        // match is case-insensitive and never spans a newline.
        bool is_compiler_output(std::string_view content) {
            static std::regex const compiler_regex(
              R"(:[0-9]+:([0-9]+:)? (error|warning|fatal error|note):|In file included from|undefined reference to|no matching function for call to|ld: symbol\(s\) not found|FAILED:|ninja: build stopped|make\[[0-9]+\]: \*\*\*)",
              std::regex_constants::icase);
            if (content.empty()) {
                return false;
            }
            return std::regex_search(std::string(content), compiler_regex);
        }

        using dana::text::strip_trailing_newlines;

    } // namespace

    static void execute_cpp_impl(basic_context& v) {
        auto head_lines = head_lines_or_throw(v);
        (void) head_lines; // cpp.sh never embeds files, so --head has no effect

        std::string content = v.input().piped() ? strip_trailing_newlines(v.input().text()) : std::string{};

        std::string output;
        if (!content.empty()) {
            if (!content.contains("```")) {
                output += "```\n";
                output += content + "\n\n";
                output += "```\n";
            } else {
                output += content + "\n\n";
            }
        }

        if (!content.empty() && is_compiler_output(content)) {
            output += R"PROMPT(
The provided output contains C++ compiler errors or warnings.
Please analyze the error messages and the provided code context.
Find the root problem and propose the smallest useful fix.
Explain the issue briefly, and provide the answer primarily as a git diff that can be applied directly.
Prefer minimal, surgical changes over broad rewrites.
)PROMPT";
        } else {
            output +=
              R"PROMPT(You are an expert C++ developer with deep knowledge of modern C++ (C++17, C++20, C++23, C++26) and strict adherence to the C++ Core Guidelines.
Follow these principles when providing C++ code:

- Use modern C++ features (auto, range-based loops, structured bindings, concepts, modules)
- Apply C++ Core Guidelines (ES, SL, NL, F, C, Enum, Con, T, I, R, Pro, E, S, Cp)
- Prioritize performance using move semantics, perfect forwarding, and minimal allocations
)PROMPT";
            output +=
              "- Minimize dependencies - prefer standard library over third-party libraries\n- Use constexpr for "
              "compile-time computation when possible\n- Apply [[nodiscard]] to functions whose return values should "
              "not "
              "be ignored\n- Prefer RAII and smart pointers for resource management\n- Leverage templates and concepts "
              "for generic programming\n- Write efficient, safe, readable, and maintainable code\n";
        }
        output += '\n';

        v.out() = std::move(output);
    }

    static node_task execute_cpp(basic_context& ctx) {
        execute_cpp_impl(ctx);
        co_return;
    }

    static void render_help_cpp(std::ostream& os) {
        os << R"EOF(Usage: prompt cpp [--head N] [FILE...]
       make 2>&1 | prompt cpp [--head N] [FILE...]

Builds a prompt for generating or editing C++ code.
If C++ compiler errors are detected on stdin, it automatically simplifies the prompt to focus on fixing the compilation issues.

Options:
  --head N   Keep only the first N lines of the embedded context
)EOF";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "cpp",
      .summary        = "Builds a prompt for generating or editing C++ code. If C++ compiler errors are detected on "
                        "stdin, it automatically simplifies the prompt to focus on fixing the compilation issues.",
      .render_help_fn = &render_help_cpp,
      .step_fn        = &execute_cpp,
      .category       = dana::tool_category::code,
    });

} // namespace dana
