#pragma once

// Display helpers for an agent node. They write through the invocation
// context's typed output pipeline instead of owning a terminal or a legacy
// result, so streaming, filters and `--head` apply uniformly.

#include "../runtime/events.hpp"

#include <cstddef>
#include <string>
#include <string_view>

namespace dana {
    struct basic_context;
    struct tool_batch_result;
} // namespace dana

namespace dana::tool_call {
    struct call;
} // namespace dana::tool_call

namespace dana::agents {

    [[nodiscard]] bool        stderr_wants_color(bool no_color);
    [[nodiscard]] std::string dimmed(std::string_view text, bool color);

    struct [[nodiscard]] agent_ui {
        basic_context* ctx      = nullptr;
        bool           color    = false;
        bool           json     = false;
        bool           no_color = false;
        bool           raw      = false;
        bool           no_tools = false;
        std::string    pending_usage;

        void status(std::string_view text) const;
        void usage(std::string_view text);
        void handle_stderr(std::string_view chunk);
        void flush_usage();
        void prose(std::string_view answer) const;
        void results(tool_batch_result const& outcome, std::size_t preview_lines, bool full);
        void tool_start(tool_call::call const& call) const;
        void turn_start(int number, int max_turns) const;
    };

    [[nodiscard]] agent_ui make_agent_ui(bool no_color, bool json, bool raw, bool no_tools);

} // namespace dana::agents
