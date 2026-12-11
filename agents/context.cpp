#include "../runtime/errors.hpp"
#include "../runtime/policy.hpp"
#include "../runtime/tool_exec.hpp"
#include "agent.hpp"

#include <utility>

namespace dana::agents {

    agent_context::agent_context(view const& chain, agent_info info) : chain_(&chain), info_(info) {}

    tool_result agent_context::run_tool_now(tool_call::call const& call) {
        if (chain_ == nullptr) {
            tool_result out;
            out.error         = error_kind::unavailable;
            out.error_message = "agent: no chain context to run a tool in\n";
            out.content       = out.error_message;
            out.exit_code     = 2;
            return out;
        }

        tool_exec::run_options options;
        options.yes       = yes_;
        options.engine    = engine_;
        options.snapshot  = snapshot_;
        // The agent is the execution boundary. The global policy engine runs
        // afterwards, so a denial here is a hard deny.
        options.authorize = [this](tool_call::call const& value, std::string& reason) {
            if (owner_ != nullptr && !owner_->authorize(value)) {
                reason = "tool '" + value.name + "' is not allowed by agent '" + std::string(info_.name) + "'\n";
                return false;
            }
            return true;
        };

        catalog_context const catalog{
          .session_id = {},
          .workspace  = chain_->env.working_dir.string(),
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
            return yes_;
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
        if (permission_) {
            return permission_(call);
        }
        return yes_;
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
