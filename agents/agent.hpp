#pragma once

// The agent layer: a stateful controller that owns the agentic loop. It decides
// the instructions, which tools are visible, which calls are authorized, how a
// result folds into context, the transport (native vs text), budgets, and when
// to stop. It may orchestrate several phases, run sub-agents, roll back turns,
// or fork the session.
//
// The prompt registry stays the tool registry. Agents select and authorize
// tools; they never register tools. Adding a tool is still one DANA_PROMPT.

#include "../runtime/facts.hpp"
#include "../runtime/prompt_registry.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_result.hpp"
#include "task.hpp"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dana {
    struct catalog_snapshot;

    namespace alias {
        struct table;
    } // namespace alias

    namespace policy {
        class engine;
    } // namespace policy
} // namespace dana

namespace dana::ai {
    struct agent_loop_options;
    struct sink_session;
} // namespace dana::ai

namespace dana::agents {

    struct [[nodiscard]] agent_info {
        std::string_view name;
        std::string_view description;
        // A unique "#rrggbb" color for the TUI and any other client that shows
        // the agent. The registry rejects a duplicate.
        std::string_view color;
    };

    struct [[nodiscard]] agent_result {
        std::string answer;
        std::string transcript;
        // The agent's folded context (what `append`/`replace` produced).
        std::string context;
        int         turns  = 0;
        int         status = 0;
        std::string error;
    };

    class agent;
    class agent_context;

    // The controller interface. `run` is the loop: it may call
    // `ai::run_agent_loop`, orchestrate several phases, run sub-agents, or hand
    // off to the chain engine.
    class agent {
      public:
        agent()          = default;
        virtual ~agent() = default;

        agent(agent const&)            = delete;
        agent& operator=(agent const&) = delete;
        agent(agent&&)                 = delete;
        agent& operator=(agent&&)      = delete;

        virtual agent_info info() const = 0;

        // The agent's instructions block. The shared prompt builder inserts it
        // before the workspace header and the tool catalog.
        [[nodiscard]] virtual std::string instructions(agent_context const&) const {
            return {};
        }

        // Catalog visibility (token economy) and execution authorization
        // (security). The global policy engine remains the second gate.
        [[nodiscard]] virtual bool visible(std::string_view) const {
            return true;
        }

        [[nodiscard]] virtual bool authorize(tool_call::call const&) const {
            return true;
        }

        // Loop defaults. Explicit CLI/session flags still win.
        virtual void configure(ai::agent_loop_options&) const {}

        virtual task<agent_result> run(agent_context& ctx, std::string_view input) = 0;
    };

    // The operations view over a session. Agents never open dana.db directly;
    // they call these helpers.
    class agent_context {
      public:
        agent_context(view const& chain, agent_info info);

        [[nodiscard]] agent_info const& info() const noexcept {
            return info_;
        }

        [[nodiscard]] view const& chain() const noexcept {
            return *chain_;
        }

        [[nodiscard]] bool has_chain() const noexcept {
            return chain_ != nullptr;
        }

        [[nodiscard]] facts const& prior() const noexcept {
            return chain_->prior;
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

        // Every registered tool the agent can see, filtered by `visible`.
        [[nodiscard]] std::vector<prompt_descriptor const*> tools() const;
        [[nodiscard]] bool                                  visible(std::string_view name) const;

        // Tool execution. `run_tool_now` is the synchronous path the callback
        // based loop uses; `run_tool` is the coroutine form custom agents await.
        [[nodiscard]] tool_result       run_tool_now(tool_call::call const& call);
        [[nodiscard]] task<tool_result> run_tool(tool_call::call call);
        [[nodiscard]] task<tool_result> run_tool(std::string_view name, nlohmann::json input);

        // Fold a result into the agent's context. The agent decides which.
        void append(tool_result const& result);
        void replace(tool_result const& result);
        void append_text(std::string_view text);
        void replace_text(std::string_view text);

        // Permission. `ask_now` returns true when the call may run.
        [[nodiscard]] bool       ask_now(tool_call::call const& call);
        [[nodiscard]] task<bool> ask(tool_call::call call);

        // Session control. These need a durable session id; the `.ai.loop`
        // path has none yet, so they report a clear error instead of guessing.
        void               rollback_now(std::size_t turns);
        task<void>         rollback(std::size_t turns = 1);
        std::string        fork_now(std::string_view boundary);
        task<std::string>  fork(std::string_view boundary = {});
        agent_result       run_subagent_now(std::string_view name, std::string const& input);
        task<agent_result> run_subagent(std::string_view name, std::string input);

        // Wiring set by the caller (the `.ai.loop` sink or the ACP session).
        void set_owner(agent const* owner) noexcept {
            owner_ = owner;
        }

        void set_session(ai::sink_session* session) noexcept {
            session_ = session;
        }

        void set_aliases(alias::table const* aliases) noexcept {
            aliases_ = aliases;
        }

        void set_native(bool native) noexcept {
            native_ = native;
        }

        void set_has_edit_tools(bool value) noexcept {
            has_edit_tools_ = value;
        }

        void set_engine(policy::engine* engine) noexcept {
            engine_ = engine;
        }

        void set_snapshot(catalog_snapshot const* snapshot) noexcept {
            snapshot_ = snapshot;
        }

        void set_yes(bool yes) noexcept {
            yes_ = yes;
        }

        void set_permission_callback(std::function<bool(tool_call::call const&)> callback) {
            permission_ = std::move(callback);
        }

        [[nodiscard]] bool native() const noexcept {
            return native_;
        }

        [[nodiscard]] bool has_edit_tools() const noexcept {
            return has_edit_tools_;
        }

        [[nodiscard]] ai::sink_session* session() const noexcept {
            return session_;
        }

        [[nodiscard]] alias::table const* aliases() const noexcept {
            return aliases_;
        }

        [[nodiscard]] std::string const& context() const noexcept {
            return context_;
        }

        void set_context(std::string text) {
            context_ = std::move(text);
        }

      private:
        view const*                                 chain_ = nullptr;
        agent_info                                  info_{};
        agent const*                                owner_          = nullptr;
        ai::sink_session*                           session_        = nullptr;
        alias::table const*                         aliases_        = nullptr;
        policy::engine*                             engine_         = nullptr;
        catalog_snapshot const*                     snapshot_       = nullptr;
        bool                                        native_         = false;
        bool                                        has_edit_tools_ = true;
        bool                                        yes_            = false;
        std::function<bool(tool_call::call const&)> permission_;
        facts                                       published_;
        std::string                                 context_;
    };

    // The shared standard loop. Plan/build override hooks, not the loop.
    class loop_agent : public agent {
      public:
        task<agent_result> run(agent_context& ctx, std::string_view input) override;
    };

    // ---- registry ----------------------------------------------------------

    using agent_factory = std::unique_ptr<agent> (*)();

    // Register a per-session factory. Fails loudly (aborts) on a duplicate name
    // or color, exactly like the prompt registry fails on capacity.
    bool register_agent(agent_info info, agent_factory factory) noexcept;

    [[nodiscard]] std::unique_ptr<agent>  create_agent(std::string_view name);
    [[nodiscard]] std::vector<agent_info> list_agents();
    [[nodiscard]] agent_info const*       find_agent_info(std::string_view name);

    // Every registered tool name the agent can see, in catalog order. Used to
    // build `.tools --only` for a restricted agent.
    [[nodiscard]] std::vector<std::string> visible_tool_names(agent const& value);

} // namespace dana::agents

// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define DANA_CAT_AGENT_I(a, b) a##b
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define DANA_CAT_AGENT(a, b) DANA_CAT_AGENT_I(a, b)

// Register an agent: DANA_AGENT("plan", "description", "#rrggbb", plan_agent);
// NOLINTNEXTLINE(cppcoreguidelines-macro-usage)
#define DANA_AGENT(NAME, DESC, COLOR, TYPE)                                                                     \
    namespace {                                                                                                 \
        [[maybe_unused]] bool const DANA_CAT_AGENT(dana_agent_reg_, __LINE__) = ::dana::agents::register_agent( \
          {NAME, DESC, COLOR},                                                                                  \
          []() -> std::unique_ptr<::dana::agents::agent> {                                                      \
              return std::make_unique<TYPE>();                                                                  \
          });                                                                                                   \
    }
