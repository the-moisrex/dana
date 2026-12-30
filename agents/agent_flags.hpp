#pragma once

// The plain flag values an agent node parses from its own invocation. This is
// not the old `agent_config`: it holds only CLI values and the resolved
// provider/agent names, with no loop objects, callbacks or session state.

#include "naming.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dana::agents {

    struct [[nodiscard]] agent_flags {
        bool        yes            = false;
        bool        read_only      = false;
        bool        agents         = true;
        bool        real_paths     = false;
        bool        any            = false;
        bool        show_tools     = false;
        bool        no_tools       = false;
        bool        print_prompt   = false;
        bool        max_turns_set  = false;
        bool        explicit_model = false;
        std::size_t tool_preview   = 12;
        std::string tools;
        std::string verify_command;
        std::string fallback_model;
        std::string model;

        std::vector<std::string> forward;
        bool                     mcp = false;
        std::vector<std::string> mcp_servers;

        int                      max_turns           = 0;
        std::size_t              max_calls_per_turn  = 64;
        std::size_t              tool_head_lines     = 400;
        std::size_t              tool_max_bytes      = std::size_t{64} * 1024;
        bool                     transcript          = false;
        std::size_t              context_tokens      = 0;
        std::size_t              reserved_completion = 4096;
        std::size_t              safety_margin       = 1024;
        std::vector<std::string> focus;
        std::string              max_steps_prompt =
          "\n\nYou have reached the step limit. Do not call any more tools. Summarize what you did and what "
          "remains, and finish with a plain answer.\n";

        std::string provider;
        std::string agent;
        bool        agent_explicit = false;
        agent_mode  mode           = agent_mode::ai;
    };

    // The agent selected by a prompt name: an explicit agent wins, then the
    // terminal's active agent, then the mode default (`plain` for chat, `build`
    // for ai).
    [[nodiscard]] std::string_view select_agent(agent_prompt_name const& parsed);

    // Parse the standard flags for a single-provider agent node. Nodes call
    // this themselves; the dispatcher only selects the node.
    [[nodiscard]] agent_flags parse_agent_flags();

    // The provider that talked most recently (this terminal, or globally).
    [[nodiscard]] std::optional<std::string> last_ai_provider(bool global);

} // namespace dana::agents
