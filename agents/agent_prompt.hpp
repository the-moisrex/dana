#pragma once

// The single entry point behind every generated `.ai.*` / `.chat.*` prompt. The
// prompt descriptor carries no per-instance data, so the entry point reads the
// name from the view and resolves the provider and agent there.

namespace dana {

    struct view;
    struct result;

    void run_agent_prompt(view const& v, result& r);

} // namespace dana
