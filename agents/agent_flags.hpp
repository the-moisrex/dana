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

namespace dana {
    struct basic_context;
}

namespace dana::agents {

    inline constexpr char const kActiveAgentEnv[] = "DANA_ACTIVE_AGENT";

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
        agent_mode  mode = agent_mode::ai;
    };

    [[nodiscard]] agent_flags parse_agent_flags(basic_context const& ctx);

    // Make `name` the active session agent for the rest of this chain process.
    // Returns true when it changed from the previous value; the caller decides
    // when to notify the editor (after prepare succeeds and not for --list).
    bool activate_agent(std::string_view name);

    // `PROMPT_AI_TOOL=1` keeps the legacy external `bin/ai.<provider>` path
    // available for the offline sink/reply tests.
    [[nodiscard]] bool legacy_external_tool_forced();

    // The provider that talked most recently (this terminal, or globally).
    [[nodiscard]] std::optional<std::string> last_ai_provider(bool global);

} // namespace dana::agents
