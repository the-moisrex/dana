#pragma once

// The execution half of the agent loop: extract the calls from an answer (or
// take native calls), run them through the shared executor, fold the results,
// and feed them back. Tool-specific behavior (guards, post-call injection,
// post-batch rechecks, repeat identity) comes from the tool registry's
// descriptor hooks; this runner never names a tool.

#include "../ai/providers/provider.hpp"
#include "../runtime/alias.hpp"
#include "../runtime/catalog_snapshot.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_exec.hpp"
#include "../runtime/tool_hooks.hpp"
#include "agent.hpp"
#include "permission.hpp"
#include "toolset.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace dana::agents {

    struct bridge;

    /// Results of one executed batch of tool calls: per-call outcomes, the
    /// folded text blocks, any extra text and whether the batch was cancelled.
    struct [[nodiscard]] tool_batch {
        std::vector<tool_batch_result::call_result> results;
        std::string                                 blocks;
        std::string                                 extra;
        // The user declined a call (or a hard policy deny stopped the batch).
        // The loop ends the turn instead of feeding the refusal back.
        bool cancelled = false;
    };

    /// Executes tool calls extracted from a text answer or supplied natively,
    /// applies the shared guards/hooks and folds the results back into text.
    struct [[nodiscard]] tool_batch_runner {
        tool_batch_runner(
          view const&             chain,
          alias::table const&     aliases,
          agent_config const&     config,
          agent_display const&    display,
          resolved_permission     permission,
          catalog_snapshot const* snapshot,
          toolset                 tools);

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

        // Borrowed, never owned: the request owns the config/display and
        // outlives the runner. Pointers (not references) keep the class
        // assignable and make the non-owning contract explicit.
        view const*             chain_;
        alias::table const*     aliases_;
        agent_config const*     config_;
        agent_display const*    display_;
        resolved_permission     permission_;
        catalog_snapshot const* snapshot_;
        toolset                 tools_;
        tool_hook_context       hook_ctx_;

        std::unordered_set<std::size_t> seen_results_;
        int                             repeated_results_    = 0;
        int                             consecutive_repeats_ = 0;
        bool                            last_failed_         = false;
        bool                            last_cancelled_      = false;
    };

} // namespace dana::agents
