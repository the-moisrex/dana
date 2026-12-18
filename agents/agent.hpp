#pragma once

// The agent layer: a controller that owns its whole run — opening the
// transport, choosing the toolset and instructions, composing permissions,
// driving the turn loop and mapping the result. The dispatcher only parses the
// CLI, resolves the provider and maps the returned `agent_result` to the chain
// result.

#include "../runtime/tool_call.hpp"
#include "../runtime/tool_result.hpp"
#include "task.hpp"
#include "turn_driver.hpp"

#include <cstddef>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace dana {
    struct view;
    struct tool_batch_result;
} // namespace dana

namespace dana::agents {

    struct agent_request;

    /// Static identity of a registered agent: its command name and one-line description.
    struct [[nodiscard]] agent_info {
        std::string_view name;
        std::string_view description;
    };

    /// Outcome of one agent run: the final answer, the folded transcript and
    /// context, and the turn/termination flags the dispatcher maps to an exit code.
    struct [[nodiscard]] agent_result {
        std::string answer;
        std::string transcript;
        // The agent's folded context (what `append`/`replace` produced).
        std::string context;
        int         turns     = 0;
        bool        exhausted = false;
        // The user declined a tool call. The answer/transcript hold the partial
        // run; the dispatcher decides the exit code, so this is not a failure.
        bool cancelled        = false;
    };

    // A fatal agent error. The loop throws it instead of returning an error
    // string; the dispatcher catches it at the boundary and maps `status` to an
    // exit code. User cancellation is a normal `agent_result` with
    // `cancelled`, not an exception.
    struct [[nodiscard]] agent_failure : std::runtime_error {
        agent_failure(tool_status const value, std::string const& message)
          : std::runtime_error(message),
            m_status(value) {}

        [[nodiscard]] tool_status status() const noexcept {
            return m_status;
        }

      private:
        tool_status m_status;
    };

    // The CLI/session knobs an agent reads. Parsed by the dispatcher; the agent
    // never parses argv itself.
    struct [[nodiscard]] agent_config {
        bool yes                   = false;
        bool read_only             = false;
        // Inject the repository's instruction files (AGENTS.md and peers) by
        // default: the target behavior. `--agents` is kept as an explicit opt-in
        // for compatibility, and there is no way to turn it off yet.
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
        // The selected model id, when known. Used only to pick a small
        // family-specific system appendix; empty means the generic prompt.
        std::string model;

        std::vector<std::string_view> forward;
        bool                          mcp = false;
        std::vector<std::string>      mcp_servers;

        loop_options loop;
    };

    // Display hooks. The agent owns the loop but never writes to a terminal
    // directly; the dispatcher supplies these.
    struct [[nodiscard]] agent_display {
        std::function<void(std::string_view)>                            status;
        std::function<void(std::string_view)>                            usage;
        std::function<void(std::string_view)>                            prose;
        std::function<void(tool_batch_result const&, std::size_t, bool)> results;
        std::function<void(int, int)>                                    turn_start;
        // One call is about to run. Reporting it before execution is what makes
        // a long edit or command visible while it happens, not just afterwards.
        std::function<void(tool_call::call const&)> tool_start;
    };

    // The controller interface. The agent owns the loop; it may drive the
    // shared `run_agent_loop` or orchestrate several phases itself.
    struct [[nodiscard]] agent {
        agent()          = default;
        virtual ~agent() = default;

        agent(agent const&)            = delete;
        agent& operator=(agent const&) = delete;
        agent(agent&&)                 = delete;
        agent& operator=(agent&&)      = delete;

        [[nodiscard]] virtual agent_info info() const = 0;

        virtual task<agent_result> run(agent_request& request) = 0;
    };

    // ---- registry ----------------------------------------------------------

    using agent_factory = std::unique_ptr<agent> (*)();

    // Register a per-session factory. Fails loudly (aborts) on a duplicate name,
    // exactly like the prompt registry fails on capacity.
    bool register_agent(agent_info info, agent_factory factory) noexcept;

    [[nodiscard]] std::unique_ptr<agent>  create_agent(std::string_view name) noexcept;
    [[nodiscard]] std::vector<agent_info> list_agents();
    [[nodiscard]] agent_info const*       find_agent_info(std::string_view name) noexcept;

} // namespace dana::agents

// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define DANA_CAT_AGENT_I(a, b) a##b
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define DANA_CAT_AGENT(a, b) DANA_CAT_AGENT_I(a, b)

// Register an agent: DANA_AGENT("plan", "description", plan_agent);
// Presentation (a color, an icon, …) is the client's concern, not the domain
// registry's, so no style token lives here.
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define DANA_AGENT(NAME, DESC, TYPE)                                                                                \
    namespace {                                                                                                     \
        [[maybe_unused]] bool const DANA_CAT_AGENT(                                                                 \
          dana_agent_reg_,                                                                                          \
          __LINE__) = ::dana::agents::register_agent({NAME, DESC}, []() -> std::unique_ptr<::dana::agents::agent> { \
            return std::make_unique<TYPE>();                                                                        \
        });                                                                                                         \
    }
