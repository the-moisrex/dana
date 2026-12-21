#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace dana {

    static void execute_gtest_impl(basic_context& v) {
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
            output += embed_file_block(file, opts, v.api_mode());
        }
        for (auto arg : sources.missing) {
            error += std::format("Warning: File not found or not a regular file: {}\n", std::string(arg));
        }

        v.out()               = std::move(output);
        v.diagnostic_buffer() = std::move(error);
    }

    static node_task execute_gtest(basic_context& ctx) {
        execute_gtest_impl(ctx);
        co_return;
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
      .render_help_fn = &render_help_gtest,
      .step_fn        = &execute_gtest,
      .category       = dana::tool_category::code,
    });

} // namespace dana
