#include "../runtime/alias.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/policy.hpp"
#include "../runtime/tool_exec.hpp"
#include "agent.hpp"
#include "bridge.hpp"
#include "tool_runner.hpp"

#include <utility>

namespace dana::agents {

    namespace {
        alias::table const& empty_aliases() {
            static alias::table const table;
            return table;
        }
    } // namespace

    agent_context::agent_context(view const& chain, agent_info info, std::string_view input)
      : chain_(&chain),
        info_(info),
        input_(input) {}

    bridge& agent_context::transport() {
        if (bridge_ == nullptr) {
            throw soft_error{"agent: no provider bridge is open\n"};
        }
        return *bridge_;
    }

    bool agent_context::has_bridge() const noexcept {
        return bridge_ != nullptr;
    }

    void agent_context::set_bridge(std::unique_ptr<bridge> value) {
        bridge_ = std::move(value);
    }

    void agent_context::set_reopen_bridge(std::function<std::unique_ptr<bridge>(std::string_view)> value) {
        reopen_bridge_ = std::move(value);
    }

    std::unique_ptr<bridge> agent_context::reopen(std::string_view model) {
        return reopen_bridge_ == nullptr ? nullptr : reopen_bridge_(model);
    }

    tool_runner& agent_context::tools() {
        if (tools_ == nullptr) {
            throw soft_error{"agent: no tool runner is configured\n"};
        }
        return *tools_;
    }

    void agent_context::set_tools(std::unique_ptr<tool_runner> value) {
        tools_ = std::move(value);
    }

    alias::table const& agent_context::aliases() const noexcept {
        return aliases_ == nullptr ? empty_aliases() : *aliases_;
    }

    tool_result agent_context::run_tool_now(tool_call::call const& call) {
        tool_exec::run_options options;
        options.yes       = config_.yes;
        options.engine    = engine_;
        options.snapshot  = snapshot_;
        options.authorize = [this](tool_call::call const& value, std::string& reason) {
            return permission_.allow(value, reason);
        };

        catalog_context const catalog{
          .session_id = {},
          .workspace  = env_of(*chain_).working_dir.string(),
          .prior      = &published_,
        };
        return tool_exec::execute(*chain_, call, catalog, options);
    }

    task<tool_result> agent_context::run_tool(tool_call::call call) {
        co_return run_tool_now(call);
    }

    task<tool_result> agent_context::run_tool(std::string_view name, nlohmann::json input) {
        tool_call::call call;
        call.name  = std::string(name);
        call.input = std::move(input);
        co_return run_tool_now(call);
    }

    void agent_context::append(tool_result const& result) {
        if (!context_.empty() && !context_.ends_with('\n')) {
            context_ += '\n';
        }
        context_ += result.content;
    }

    void agent_context::replace(tool_result const& result) {
        context_ = result.content;
    }

    void agent_context::append_text(std::string_view text) {
        if (!context_.empty() && !context_.ends_with('\n')) {
            context_ += '\n';
        }
        context_ += text;
    }

    void agent_context::replace_text(std::string_view text) {
        context_ = text;
    }

    bool agent_context::ask_now(tool_call::call const& call) {
        if (engine_ == nullptr) {
            return config_.yes;
        }
        std::vector<std::string> argv;
        try {
            argv = tool_call::to_argv(call);
        } catch (prompt_error const&) {
            return false;
        }
        auto const decision = engine_->evaluate_tool(call.name, argv);
        if (decision.verdict == policy::engine::action::allow) {
            return true;
        }
        if (decision.verdict == policy::engine::action::deny) {
            return false;
        }
        return config_.yes;
    }

    task<bool> agent_context::ask(tool_call::call call) {
        co_return ask_now(call);
    }

    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    void agent_context::rollback_now(std::size_t) {
        throw soft_error{"agent: rollback needs a durable session; this path has none yet\n"};
    }

    task<void> agent_context::rollback(std::size_t turns) {
        rollback_now(turns);
        co_return;
    }

    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    std::string agent_context::fork_now(std::string_view) {
        throw soft_error{"agent: fork needs a durable session; this path has none yet\n"};
    }

    task<std::string> agent_context::fork(std::string_view boundary) {
        co_return fork_now(boundary);
    }

    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    agent_result agent_context::run_subagent_now(std::string_view, std::string const&) {
        throw soft_error{"agent: sub-agents need a durable session; this path has none yet\n"};
    }

    task<agent_result> agent_context::run_subagent(std::string_view name, std::string input) {
        co_return run_subagent_now(name, input);
    }

} // namespace dana::agents
