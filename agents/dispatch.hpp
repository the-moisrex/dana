#pragma once

// The single dispatcher behind every generated `.ai.*` / `.chat.*` prompt. The
// prompt descriptor carries no per-instance data, so the dispatcher reads the
// name from the view and resolves the provider and agent there.

namespace dana {

    struct view;
    struct result;

    // todo: is dispatch a good name for this?
    void execute_agent_prompt(view const& v, result& r);

} // namespace dana
