#pragma once

// The dispatcher's step-boundary state machine, extracted so every merge,
// failure, restore, clear, passthrough and stdin rule is testable without a
// full prompt run. The dispatcher remains the caller and still owns output,
// history, finalizers and the actual step loop.
//
// Direct context mutations (`ctx.clear()`, `ctx.replace_context()`, ...) are
// immediate and non-transactional: the tool is responsible for doing fallible
// work before mutating. This component only interprets the outcome the
// dispatcher receives after the invocation returns.

#include "chain_state.hpp"
#include "sink_types.hpp"
#include "wire.hpp"

#include <string>
#include <string_view>

namespace dana {

    struct [[nodiscard]] step_input {
        std::string_view stdin_text;
        bool             stdin_pending = false;
        bool             keeps_stdin   = false;
        bool             stream_output = true;
        bool             inner_process = false;
        sink_options     options;
    };

    struct [[nodiscard]] step_update {
        bool             abort = false;
        std::string_view merge = "replace";
    };

    // Owns the accumulated chain state and the pending-stdin flag while a sink
    // run is executing. `materialize_input` builds one sink's input (spending a
    // pending pipe when the sink accepts it); `apply` folds the finished
    // outcome back into the context.
    class [[nodiscard]] step_boundary {
      public:
        step_boundary(chain_state& state, bool& stdin_pending) noexcept
          : m_state(&state),
            m_stdin_pending(&stdin_pending) {}

        [[nodiscard]] std::string materialize_input(step_input& input);
        [[nodiscard]] step_update apply(segment_outcome const& outcome,
                                        sink_options const&   options,
                                        bool                  append_context);

        [[nodiscard]] chain_state& state() noexcept {
            return *m_state;
        }

      private:
        chain_state* m_state;
        bool*        m_stdin_pending;
    };

    // Pure helpers exposed for tests and other callers that need one rule.
    [[nodiscard]] std::string join_blocks(std::string_view prefix, std::string_view body);
    [[nodiscard]] bool        outcome_has_output(segment_outcome const& outcome);

} // namespace dana
