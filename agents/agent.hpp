#pragma once

// The agent layer: a stateful controller that owns the agentic loop. It talks to
// the model through a bridge, inspects the answer, extracts the tool calls,
// decides what to run, runs them through a tool_runner, folds the results, and
// loops. The prompt registry stays the tool registry; agents select and use
// tools, they never register them.

#include "../runtime/facts.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_result.hpp"
#include "permission.hpp"
#include "task.hpp"
#include "toolset.hpp"
#include "turn_loop.hpp"

#include <cstddef>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace dana {
    struct catalog_snapshot;
    struct view;

    namespace alias {
        struct table;
    } // namespace alias

    namespace policy {
        class engine;
    } // namespace policy

    struct tool_batch_result;
} // namespace dana

namespace dana::agents {

    struct bridge;
    struct tool_runner;

    struct [[nodiscard]] agent_info {
        std::string_view name;
        std::string_view description;
    };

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
        tool_status status;

        agent_failure(tool_status const value, std::string const& message)
          : std::runtime_error(message),
            status(value) {}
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

    struct agent;

    // The operations view over a session. Agents never open dana.db directly;
    // they call these helpers.
    struct agent_context {
      public:
        agent_context(view const& chain, agent_info info, std::string_view input);

        [[nodiscard]] agent_info const& info() const noexcept {
            return info_;
        }

        [[nodiscard]] view const& chain() const noexcept {
            return *chain_;
        }

        [[nodiscard]] std::string const& input() const noexcept {
            return input_;
        }

        [[nodiscard]] facts const& prior() const noexcept {
            return prior_of(*chain_);
        }

        [[nodiscard]] facts& published() noexcept {
            return published_;
        }

        void publish(std::string_view key, std::string_view value) {
            published_.set(key, value);
        }

        void unpublish(std::string_view key) {
            published_.erase(key);
        }

        // ---- wiring ---------------------------------------------------------

        [[nodiscard]] bridge& transport();
        [[nodiscard]] bool    has_bridge() const noexcept;
        // The context owns the opened conversation and may replace it (the chat
        // fallback reopens with another model), so ownership transfer is a
        // `unique_ptr`, not a borrowed `bridge&&`.
        void set_bridge(std::unique_ptr<bridge> value);
        void set_reopen_bridge(std::function<std::unique_ptr<bridge>(std::string_view)> value);
        // Re-open the provider with another model (the chat fallback). Returns
        // null when no factory was wired.
        [[nodiscard]] std::unique_ptr<bridge> reopen(std::string_view model);

        [[nodiscard]] tool_runner& tools();
        void                       set_tools(std::unique_ptr<tool_runner> value);

        [[nodiscard]] toolset const& tools_visible() const noexcept {
            return tools_visible_;
        }

        void set_tools_visible(toolset value) {
            tools_visible_ = std::move(value);
        }

        [[nodiscard]] permission_gate const& permission() const noexcept {
            return permission_;
        }

        void set_permission(permission_gate value) {
            permission_ = std::move(value);
        }

        [[nodiscard]] agent_config& config() noexcept {
            return config_;
        }

        [[nodiscard]] agent_config const& config() const noexcept {
            return config_;
        }

        void set_config(agent_config value) {
            config_ = std::move(value);
        }

        [[nodiscard]] agent_display& display() noexcept {
            return display_;
        }

        [[nodiscard]] agent_display const& display() const noexcept {
            return display_;
        }

        void set_display(agent_display value) {
            display_ = std::move(value);
        }

        [[nodiscard]] alias::table const& aliases() const noexcept;

        void set_aliases(alias::table const* value) noexcept {
            aliases_ = value;
        }

        [[nodiscard]] bool native() const noexcept {
            return native_;
        }

        void set_native(bool value) noexcept {
            native_ = value;
        }

        [[nodiscard]] bool has_edit_tools() const noexcept {
            return has_edit_tools_;
        }

        void set_has_edit_tools(bool value) noexcept {
            has_edit_tools_ = value;
        }

        [[nodiscard]] policy::engine* engine() const noexcept {
            return engine_;
        }

        void set_engine(policy::engine* value) noexcept {
            engine_ = value;
        }

        [[nodiscard]] catalog_snapshot const* snapshot() const noexcept {
            return snapshot_;
        }

        void set_snapshot(catalog_snapshot const* value) noexcept {
            snapshot_ = value;
        }

        [[nodiscard]] std::string const& catalog() const noexcept {
            return catalog_;
        }

        void set_catalog(std::string value) {
            catalog_ = std::move(value);
        }

        [[nodiscard]] std::string const& fingerprint() const noexcept {
            return fingerprint_;
        }

        void set_fingerprint(std::string value) {
            fingerprint_ = std::move(value);
        }

        // ---- folded context -------------------------------------------------

        [[nodiscard]] std::string const& context() const noexcept {
            return context_;
        }

        void set_context(std::string text) {
            context_ = std::move(text);
        }

        void append(tool_result const& result);
        void replace(tool_result const& result);
        void append_text(std::string_view text);
        void replace_text(std::string_view text);

        // ---- tools ----------------------------------------------------------

        [[nodiscard]] tool_result       run_tool_now(tool_call::call const& call);
        [[nodiscard]] task<tool_result> run_tool(tool_call::call call);
        [[nodiscard]] task<tool_result> run_tool(std::string_view name, nlohmann::json input);

        [[nodiscard]] bool       ask_now(tool_call::call const& call);
        [[nodiscard]] task<bool> ask(tool_call::call call);

        // ---- session control ------------------------------------------------

        void               rollback_now(std::size_t turns);
        task<void>         rollback(std::size_t turns = 1);
        std::string        fork_now(std::string_view boundary);
        task<std::string>  fork(std::string_view boundary = {});
        agent_result       run_subagent_now(std::string_view name, std::string const& input);
        task<agent_result> run_subagent(std::string_view name, std::string input);

      private:
        view const* chain_ = nullptr;
        agent_info  info_{};
        std::string input_;
        std::string context_;

        std::unique_ptr<bridge>      bridge_;
        std::unique_ptr<tool_runner> tools_;
        toolset                      tools_visible_;
        permission_gate              permission_;
        agent_config                 config_;
        agent_display                display_;
        alias::table const*          aliases_        = nullptr;
        policy::engine*              engine_         = nullptr;
        catalog_snapshot const*      snapshot_       = nullptr;
        bool                         native_         = false;
        bool                         has_edit_tools_ = true;
        std::string                  catalog_;
        std::string                  fingerprint_;
        facts                        published_;

        std::function<std::unique_ptr<bridge>(std::string_view)> reopen_bridge_;
    };

    // The controller interface. The agent owns the loop; it may drive the
    // standard `run_loop` or orchestrate several phases itself.
    struct agent {
      public:
        agent()          = default;
        virtual ~agent() = default;

        agent(agent const&)            = delete;
        agent& operator=(agent const&) = delete;
        agent(agent&&)                 = delete;
        agent& operator=(agent&&)      = delete;

        [[nodiscard]] virtual agent_info info() const = 0;

        // The tools this agent advertises. A value the agent builds, not a
        // per-call visibility hook.
        // todo: pre-defined toolsets is not a good design; an agent might need allow for different toolsets based on user's input; for example if the user is running things like `.read ... .clang-tidy` we can optimize that to only allow .clang-tidy and edit tools; a pre-defined member function like this don't allow for that; to be fair, this function can be good, but toolset management should be done inside the agent, not outside of it.
        [[nodiscard]] virtual toolset tools() const {
            return {};
        }

        // The agent's instructions block. The shared prompt builder inserts it
        // before the workspace header and the tool catalog.
        // todo: pre-defined instructions are an stupid idea for agent. The agent run-loop itself must know what to do, and what instructions to add and what not. This is a bad design.
        [[nodiscard]] virtual std::string instructions(agent_context const&) const {
            return {};
        }

        // True when the agent must never mutate the workspace. The permission
        // layer turns mutation and shell into hard denies; the agent's own
        // predicate stays a second, narrower gate.
        // todo: we must do this in a general way with permissions/policy; we should not need this.
        [[nodiscard]] virtual bool read_only() const {
            return false;
        }

        // The agent's own execution gate. The dispatcher installs it on the
        // context; the global policy engine stays the second gate.
        // todo: permissions must be done inside the agent looping, not be handed over as a pre-defined thing.
        [[nodiscard]] virtual permission_gate permission() const {
            return {};
        }

        virtual task<agent_result> run(agent_context& ctx) = 0;
    };

    // ---- registry ----------------------------------------------------------

    using agent_factory = std::unique_ptr<agent> (*)();

    // Register a per-session factory. Fails loudly (aborts) on a duplicate name,
    // exactly like the prompt registry fails on capacity.
    bool register_agent(agent_info info, agent_factory factory) noexcept;

    [[nodiscard]] std::unique_ptr<agent>  create_agent(std::string_view name);
    [[nodiscard]] std::vector<agent_info> list_agents();
    [[nodiscard]] agent_info const*       find_agent_info(std::string_view name);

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
