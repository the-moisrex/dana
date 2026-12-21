#pragma once

#include "basic_context.hpp"
#include "stage.hpp"

namespace dana {

    struct tool_descriptor;

    // The single invocation helper for in-process tool execution. It runs the
    // tool's middleware node and propagates errors unchanged
    // (`tool_error`/`usage_error`/`std::exception`).
    void invoke_tool(tool_descriptor const& desc, basic_context& ctx);
} // namespace dana
