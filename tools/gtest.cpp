#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace dana {

    static void execute_gtest(view const& v, result& r) {
        auto opts = file_options_or_throw(v);

        std::string output =
          R"PROMPT(Write comprehensive unit tests for the following C++ code using Google Test (gtest).
This code is part of a C++ web framework named web++.
Focus on:
- Clear and descriptive test names.
- Proper Setup/Teardown (using TEST_F and fixtures if necessary).
- Edge cases and typical web framework scenarios (e.g., malformed inputs, boundaries).
- Standard gtest macros (EXPECT_EQ, ASSERT_TRUE, EXPECT_THROW, etc.).
Provide the complete test code implementation.

)PROMPT";

        std::string error;
        auto        sources = collect_file_args(v);
        for (auto const& file : sources.files) {
            output += std::format("File: {}\n\n```{}\n", file.filename().string(), infer_lang(file));
            output += number_lines(trim_context_nl(read_file(file), opts.head_lines), opts.numbered);
            output += "\n```\n";
        }
        for (auto arg : sources.missing) {
            error += std::format("Warning: File not found or not a regular file: {}\n", std::string(arg));
        }

        r.out = std::move(output);
        r.err = std::move(error);
    }

    static void render_help_gtest(std::ostream& os) {
        os << file_usage_help("gtest") << R"EOF(
Ask the AI to write Google Test (gtest) unit tests for the provided code.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "gtest",
      .summary        = "Ask the AI to write Google Test (gtest) unit tests for the provided code.",
      .execute_fn     = &execute_gtest,
      .render_help_fn = &render_help_gtest,
      .category       = dana::tool_category::code,
    });

} // namespace dana
