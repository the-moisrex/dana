#pragma once

// A child-process bridge for interactive prompts.
//
// Chain-mode runs execute `.ai.*` prompts as a child process whose stdout and
// stderr are pipes owned by the ACP agent. The child still has the controlling
// terminal, so its default `tty_ask` would write straight into the editor's
// screen. Instead the parent passes one end of a socketpair in `DANA_ASK_FD`;
// the child sends a newline-delimited JSON request and waits for a JSON reply,
// and the parent forwards it to the editor over ACP. When the variable is
// absent (a normal CLI run) the callers fall back to the TTY reader.

#include "permission.hpp"
#include "question.hpp"
#include "tool_call.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dana::ask_bridge {

    // True when this process was started with a usable `DANA_ASK_FD`.
    [[nodiscard]] bool available();

    // Ask for permission through the bridge. Falls back to a reject when the
    // channel disappears mid-request, so a broken parent never grants silently.
    [[nodiscard]] permission::reply ask_permission(permission::request const& req);

    // Ask the user structured questions through the bridge. `nullopt` means the
    // user dismissed the prompt.
    [[nodiscard]] std::optional<question::answer> ask_question(std::vector<question::item> const& items);

    // Fire-and-forget progress. A chain child tells the editor what it is doing
    // (which tool started, and how it finished) without waiting for a reply, so
    // chain-mode runs show the same per-call activity as an in-process turn.
    // Both are no-ops when the bridge is unavailable.
    void tool_started(tool_call::call const& call);
    void tool_finished(
      std::string_view call_id,
      std::string_view tool_name,
      std::string_view output,
      int              exit_code,
      bool             succeeded,
      bool             folded = false);
    // Tell the editor whether the chain step's direct output should be folded.
    void output_folded(bool folded);
    // Stream a reasoning delta so the editor can show it as a foldable thought.
    void thinking(std::string_view text);

    // Report the effective agent selected by this chain step, so the editor can
    // keep its session agent (and TUI badge) in sync.
    void agent_selected(std::string_view name);

    // Forward a provider usage report so the editor can update its token
    // counters and attach usage to the response being produced.
    void usage(nlohmann::json const& data);

    // Tell the editor which provider/model the child resolved for this turn, so
    // the status line and response footer can name the actual model in use.
    void model(std::string_view provider, std::string_view model);

} // namespace dana::ask_bridge
