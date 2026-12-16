#pragma once

namespace dana {

    struct view;
    struct result;

    /**
     * The single entry point behind every generated `.ai.*` / `.chat.*` prompt.
     * The prompt descriptor carries no per-instance data, so the entry point reads the
     * name from the view and resolves the provider and agent there.
     */
    void run_agent_prompt(view const&, result&);

} // namespace dana
