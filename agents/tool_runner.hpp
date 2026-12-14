#pragma once

// The execution half of the agent loop: extract the calls from an answer (or
// take native calls), run them through the shared executor, fold the results,
// and feed them back. Repeat detection, the read-before-edit guard, `--verify`
// and the clang-tidy recheck live here, so every agent shares one path.

#include "../ai/providers/provider.hpp"
#include "../runtime/diagnostics.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_exec.hpp"
#include "agent.hpp"
#include "permission.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace dana::agents {

    struct bridge;

    struct [[nodiscard]] tool_batch {
        std::vector<tool_exec::outcome::call_result> results;
        std::string                                  blocks;
        std::string                                  extra;
        // The user declined a call (or a hard policy deny stopped the batch).
        // The loop ends the turn instead of feeding the refusal back.
        bool cancelled = false;
    };

    struct [[nodiscard]] tool_runner {
        tool_runner(view const&             chain,
                    alias::table const&     aliases,
                    agent_config const&     config,
                    agent_display const&    display,
                    permission_gate         permission,
                    catalog_snapshot const* snapshot);

        void set_snapshot(catalog_snapshot const* value) noexcept {
            snapshot_ = value;
        }

        [[nodiscard]] std::optional<tool_batch> run_text(std::string_view answer);
        [[nodiscard]] std::optional<tool_batch> run_native(std::vector<ai::native_call> const& calls,
                                                           bridge&                             transport);

        [[nodiscard]] bool last_failed() const noexcept {
            return last_failed_;
        }

        [[nodiscard]] bool last_cancelled() const noexcept {
            return last_cancelled_;
        }

      private:
        [[nodiscard]] std::optional<tool_batch> execute_batch(std::vector<tool_call::call> calls, std::size_t found);

        // Borrowed, never owned: the context owns the config/display and
        // outlives the runner. Pointers (not references) keep the class
        // assignable and make the non-owning contract explicit.
        view const*             chain_;
        alias::table const*     aliases_;
        agent_config const*     config_;
        agent_display const*    display_;
        permission_gate         permission_;
        catalog_snapshot const* snapshot_;

        std::unordered_set<std::size_t>              seen_results_;
        std::unordered_map<std::string, std::string> read_versions_;
        // Instruction files already in the prompt (the initial discovery plus
        // any injected after a read), keyed by canonical path.
        std::unordered_set<std::string> seen_instructions_;
        int                             repeated_results_    = 0;
        int                             consecutive_repeats_ = 0;
        bool                            last_failed_         = false;
        bool                            last_cancelled_      = false;

        // todo: clang-tidy MUST NOT be implement in the agents directory; the `prompt` clang-tidy tool should register callbacks, and we call the those general callbacks in the engine
        bool                                 tidy_active_ = false;
        std::vector<diagnostics::diagnostic> tidy_baseline_;
    };

} // namespace dana::agents
