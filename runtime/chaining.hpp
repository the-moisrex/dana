#pragma once

#include "../core/strings.hpp"
#include "sink_types.hpp"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    struct tool_descriptor;

    struct [[nodiscard]] prompt_invocation {
        std::string_view name{};
        // Arguments before the body (a body-taking prompt's flags and selector).
        std::vector<std::string_view> args{};
        // todo: don't we have a proper history tracking? What is this? Where are the facts? Why are we storing raw strings?
        // The raw tokens between the body opener and its matching `.end`, kept
        // verbatim for legacy consumers and diagnostics.
        std::vector<std::string_view> body{};
        // Structured body sub-plan (D18): the body parsed as its own linear
        // chain with an explicit `.end` boundary. Empty for non-body prompts.
        std::vector<prompt_invocation> body_invocations{};
    };

    struct [[nodiscard]] chain_result {
        std::vector<prompt_invocation> invocations;
        std::string                    error; // non-empty: the chain cannot be parsed (bad .end, missing .end)
    };

    // No fixed limits: the arguments are views into argv, so an arbitrary chain
    // costs one small vector per invocation and nothing is silently truncated.
    chain_result parse_chain(text::string_views argv, std::span<tool_descriptor const> registry);

    // A maximal run of ordinary prompts or sinks, in argv order. A normal run is
    // one batch (parallel when no stdin is pending); a sink run chains its sinks
    // in order, each answer becoming the next sink's context.
    struct [[nodiscard]] chain_run {
        std::size_t begin = 0;
        std::size_t end   = 0;
        bool        sink  = false;
    };

    struct [[nodiscard]] chain_plan {
        std::vector<chain_run> runs;
        std::string            error; // non-empty: the chain cannot be executed
    };

    // Partition a parsed chain into maximal normal/sink runs.
    chain_plan plan_chain(chain_result const& chain, std::span<tool_descriptor const> registry);

} // namespace dana
