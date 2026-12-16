#pragma once

// The chain-backed implementation of `session_ops`: folded context and
// published facts for one chain run. Durable rollback/fork/subagent operations
// need a session store and report that they are unavailable on this path.

#include "../runtime/facts.hpp"
#include "../runtime/stage.hpp"
#include "request.hpp"

#include <string>
#include <string_view>

namespace dana::agents {

    /// `session_ops` implementation backed by the current chain run: it folds
    /// context in memory and publishes facts, while durable operations report
    /// that they are unavailable without a session store.
    struct [[nodiscard]] chain_session_ops final : session_ops {
        explicit chain_session_ops(view const& chain) : m_chain(&chain) {}

        void publish(std::string_view const key, std::string_view const value) override {
            m_published.set(key, value);
        }

        void unpublish(std::string_view const key) override {
            m_published.erase(key);
        }

        [[nodiscard]] std::string const& context() const override {
            return m_context;
        }

        void append(tool_result const& result) override;
        void replace(tool_result const& result) override;
        void append_text(std::string_view text) override;
        void replace_text(std::string_view text) override;

        void                       rollback(std::size_t turns) override;
        [[nodiscard]] std::string  fork(std::string_view boundary) override;
        [[nodiscard]] agent_result run_subagent(std::string_view name, std::string input) override;

        [[nodiscard]] facts const& prior() const noexcept {
            return prior_of(*m_chain);
        }

        [[nodiscard]] facts& published() noexcept {
            return m_published;
        }

      private:
        view const* m_chain = nullptr;
        std::string m_context;
        facts       m_published;
    };

} // namespace dana::agents
