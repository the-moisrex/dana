#include "session.hpp"

#include "../runtime/errors.hpp"

#include <utility>

namespace dana::agents {

    void chain_session_ops::append(tool_result const& result) {
        if (!context_.empty() && !context_.ends_with('\n')) {
            context_ += '\n';
        }
        context_ += result.content;
    }

    void chain_session_ops::replace(tool_result const& result) {
        context_ = result.content;
    }

    void chain_session_ops::append_text(std::string_view text) {
        if (!context_.empty() && !context_.ends_with('\n')) {
            context_ += '\n';
        }
        context_ += text;
    }

    void chain_session_ops::replace_text(std::string_view text) {
        context_ = text;
    }

    void chain_session_ops::rollback(std::size_t /*turns*/) {
        throw soft_error{"agent: rollback needs a durable session; this path has none yet\n"};
    }

    std::string chain_session_ops::fork(std::string_view /*boundary*/) {
        throw soft_error{"agent: fork needs a durable session; this path has none yet\n"};
    }

    agent_result chain_session_ops::run_subagent(std::string_view /*name*/, std::string /*input*/) {
        throw soft_error{"agent: sub-agents need a durable session; this path has none yet\n"};
    }

} // namespace dana::agents
