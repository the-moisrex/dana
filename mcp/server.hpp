#pragma once

// The MCP server: expose Dana's callable prompt registry over stdio.
//
// `tools/list` advertises every prompt that declares an input schema (the same
// set `.tools --for native` shows). `tools/call` builds a `tool_call::call` and
// dispatches through `tool_exec::execute`, so the remote caller gets the same
// validation, policy and output handling as a local model.

#include <cstddef>

namespace dana::mcp {

    struct [[nodiscard]] server_options {
        // Turn policy asks into allows (never overrides a deny). Without it, a
        // call that needs approval fails cleanly because a stdio server has no
        // terminal to ask on.
        bool yes                      = false;
        // Bound the model-facing result content.
        std::size_t max_content_bytes = std::size_t{64} * 1024;
    };

    // Parse `--mcp-server [--yes] [--max-content-bytes N]` and run the loop until
    // stdin closes. Returns a process exit code.
    int run_stdio_server(int argc, char** argv);

} // namespace dana::mcp
