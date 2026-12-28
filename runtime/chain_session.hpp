#pragma once

// Per-terminal chain continuation state.
//
// A standalone `prompt ...` invocation has no long-lived session object, while
// the TUI/ACP keeps its chain state in the ACP session record. To let `.reply`
// continue the last `.ai.*`/`.chat.*` across separate terminal invocations (and
// let a TUI session continue a CLI one), the runner mirrors the small amount of
// state a reply needs — the last actor, its answer and the accumulated context —
// in the unified state store, keyed by terminal identity and working directory.

#include "terminal.hpp"

#include <filesystem>
#include <optional>
#include <string>

namespace dana::chain_session {

    struct [[nodiscard]] state {
        std::string session_id; // last session this terminal/cwd worked in
        std::string actor;
        std::string answer;
        std::string context;
        double      updated = 0;
    };

    [[nodiscard]] std::optional<state> load(terminal::id const& who, std::filesystem::path const& cwd);
    void save(terminal::id const& who, std::filesystem::path const& cwd, state const& value);
    void clear(terminal::id const& who, std::filesystem::path const& cwd);

} // namespace dana::chain_session
