#pragma once

// The awaitable tool-batch primitive for agent nodes: extract calls from a text
// answer (or take native calls), run them through the shared executor, fold the
// results, and feed them back. Guards, hooks, repeat detection and verify stay
// here; the node supplies its own flags, toolset and permission.

#include "../ai/providers/provider.hpp"
#include "../runtime/alias.hpp"
#include "../runtime/catalog_snapshot.hpp"
#include "../runtime/co_task.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_exec.hpp"
#include "../runtime/tool_hooks.hpp"
#include "agent_flags.hpp"
#include "permission.hpp"
#include "toolset.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace dana::agents {

    struct agent_ui;
    struct bridge;

    struct [[nodiscard]] tool_batch {
        std::vector<tool_batch_result::call_result> results;
        std::string                                 blocks;
        std::string                                 extra;
        bool                                        cancelled = false;
    };

    struct [[nodiscard]] tool_batch_state {
        tool_batch_state(
          basic_context const&    chain,
          alias::table const&     aliases,
          agent_flags const&      flags,
          agent_ui&               ui,
          resolved_permission     permission,
          catalog_snapshot const* snapshot,
          toolset                 tools);

        [[nodiscard]] co_task<std::optional<tool_batch>> run_text(std::string_view answer);
        [[nodiscard]] co_task<std::optional<tool_batch>> run_native(std::vector<ai::native_call> const& calls,
                                                                    bridge&                             transport);

        [[nodiscard]] bool last_failed() const noexcept {
            return last_failed_;
        }

        [[nodiscard]] bool last_cancelled() const noexcept {
            return last_cancelled_;
        }

      private:
        [[nodiscard]] std::optional<tool_batch> execute_batch(std::vector<tool_call::call> calls, std::size_t found);

        basic_context const*    chain_;
        alias::table const*     aliases_;
        agent_flags const*      flags_;
        agent_ui*               ui_;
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
