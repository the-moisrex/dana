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

#include <optional>
#include <string>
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

} // namespace dana::ask_bridge
