#pragma once

#include "../core/strings.hpp"

#include <filesystem>
#include <string_view>

namespace dana {

    // Whole-line shell completion, the entry point `shell/completions.fish` calls:
    //
    //     prompt --complete-line <CURRENT> [PREV…]
    //
    // `current` is the token being completed (possibly empty) and `prior` the
    // tokens already typed after `prompt`. The dispatcher classifies the position
    // itself — the head, the start of the next `.name`/`-name` step, or an argument
    // of the open prompt — and prints `value<TAB>description` lines, so the shell
    // script only has to forward the command line. Answered before the clipboard is
    // initialized and before stdin is read: completion never runs a prompt.
    //
    // Returns whether the shell should add its own path candidates at this
    // position. The dispatcher already prints file candidates for prompts that
    // declare them, so this only answers for the prompts that rely on the shell:
    // it is false at a step boundary, after an AI provider's value flag (`-m`,
    // `--system`, …) and at an AI provider's bare positional argument, where the
    // operands are models rather than paths. `emit` is false for the query form
    // (`prompt --complete-files`), which computes the answer without printing.
    bool complete_line(
      std::string_view             current,
      text::string_views           prior,
      std::filesystem::path const& git_root,
      std::ostream&                out,
      bool                         emit = true);

} // namespace dana
