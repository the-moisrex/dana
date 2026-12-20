#pragma once

#include "basic_context.hpp"
#include "stage.hpp"

namespace dana {

    struct tool_descriptor;

    // The single invocation helper for in-process tool execution. It selects the
    // middleware node when present, otherwise calls the legacy `exec_fn` through
    // the temporary view/result adapter. Errors propagate unchanged
    // (`tool_error`/`usage_error`/`std::exception`).
    void invoke_tool(tool_descriptor const& desc, basic_context& ctx);

    // Compatibility boundary for callers that still hold a legacy `(view, result)`
    // pair. The context owns the invocation state; the result is filled on return.
    void invoke_tool(tool_descriptor const& desc,
                     view const&                input,
                     result&                    output,
                     invocation_options         options = {});
} // namespace dana
