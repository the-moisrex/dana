#include "../runtime/tool_descriptor.hpp"

constexpr std::string_view prompt =
  R"PROMPT(Write comprehensive unit tests for the following C++ code using Google Test (gtest).
This code is part of a C++ web framework named web++.
Focus on:
- Clear and descriptive test names.
- Proper Setup/Teardown (using TEST_F and fixtures if necessary).
- Edge cases and typical web framework scenarios (e.g., malformed inputs, boundaries).
- Standard gtest macros (EXPECT_EQ, ASSERT_TRUE, EXPECT_THROW, etc.).
Provide the complete test code implementation.

)PROMPT";

constexpr std::string_view summary =
  R"PROMPT(Ask the AI to write Google Test (gtest) unit tests for the provided code.)PROMPT";

DANA_TOOL({
  .name           = "gtest",
  .summary        = summary,
  .render_help_fn = summary | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
