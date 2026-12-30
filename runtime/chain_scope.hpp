#pragma once

// Session/run-scoped execution services carried by `basic_context`.
//
// A `chain_scope` replaces the process environment variables and socket bridge
// that used to pass session identity, reply state, policy grants, interactive
// callbacks, cancellation and progress events into child chain runs. The
// top-level run (CLI, ACP, `.each`, `.exec`, tests) owns the scope on its stack
// and passes a non-owning pointer through `invocation_options` /
// `basic_context`. Nested runs create a child scope with `child()`.

#include "cancel.hpp"
#include "permission.hpp"
#include "progress.hpp"
#include "question.hpp"

#include <functional>
#include <string>
#include <vector>

namespace dana::ui {
    struct sink;
    struct emitted_component;
} // namespace dana::ui

namespace dana {

    struct [[nodiscard]] chain_scope {
        // Identity/state.
        std::string session_id;      // ACP session id, or empty
        std::string history_parent;  // parent run id for nested runs
        std::string history_current; // current run id (set by the recorder)
        bool        inner = false;   // nested chain (.each/.exec)
        int         depth = 0;       // nesting depth

        // Reply/session state.
        std::string reply_actor;     // last .ai.*/.chat.* actor
        std::string reply_answer;    // previous answer for .reply prefix stripping
        std::string active_agent;    // ambient agent for bare .ai.<provider>
        std::string published_agent; // last agent reported to the transport

        // Policy.
        bool                     yes = false;
        std::vector<std::string> grants; // pre-approved programs (from .each)

        // Cancellation. `should_cancel` is an optional transport poll (ACP reads
        // its connection for `session/cancel`); `cancel` is the cooperative token.
        cancel_token          cancel;
        std::function<bool()> should_cancel;

        [[nodiscard]] bool is_cancelled() const {
            return cancel.cancelled() || (should_cancel && should_cancel());
        }

        // Interactive callbacks. Empty means "use the TTY fallback".
        permission::ask_fn                              permission_ask;
        question::ask_fn                                question_ask;
        std::function<void(permission::request const&)> on_always;

        // Progress/events.
        std::function<void(progress_event const&)> on_progress;

        // Optional rich UI sink. Tools that yield components dispatch here; the
        // text rendering still goes through the normal output pipeline.
        ui::sink* ui_sink = nullptr;

        // Emit a typed progress event when a receiver is installed.
        void emit_progress(progress_event const& event) const {
            if (on_progress) {
                on_progress(event);
            }
        }

        // Build a nested scope: copy inherited services, mark inner, bump depth,
        // and parent the child's history to the current run.
        [[nodiscard]] chain_scope child() const {
            chain_scope nested    = *this;
            nested.inner          = true;
            nested.depth          = depth + 1;
            nested.history_parent = history_current.empty() ? history_parent : history_current;
            nested.history_current.clear();
            return nested;
        }
    };

} // namespace dana
