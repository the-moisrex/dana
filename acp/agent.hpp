#pragma once

// The ACP agent (Phase 8B): expose Dana's session/agent functionality to editor
// clients over stdio.
//
// The agent owns sessions (`session/new`, `session/load`, `session/resume`),
// runs a prompt turn through the same agent loop/tool executor/policy as
// `.ai.loop`, streams `session/update` notifications, and turns a policy `ask`
// into an ACP `session/request_permission` request.

#include <cstddef>
#include <string>
#include <vector>

namespace dana::acp {

    // The knobs an ACP client can set when it starts the agent: approval mode,
    // content limits, the default provider/agent, and turn bounds.
    // todo: `acp/agent` will be confused with `agents` idea and directory
    struct [[nodiscard]] agent_options {
        // Turn policy asks into allows (never overrides a deny). Without it, an
        // `ask` becomes a `session/request_permission` request.
        bool yes                      = false;
        // Bound the model-facing result content.
        std::size_t max_content_bytes = std::size_t{64} * 1024;
        // Provider used for prompt turns (an API provider with native tools is
        // the intended case).
        std::string provider          = "openai";
        // Default agent for new sessions (`plain`, `plan`, `build`, …). A
        // client may override it per session through `session/new` or
        // `session/set_agent`.
        std::string agent             = "build";
        // Arguments forwarded to the provider's CLI parser (`-m`, `--base-url`,
        // `--api-key`, `--system`, …).
        std::vector<std::string> provider_args;
        // Turn cap. 0 = unlimited. When `max_turns_set` is false the agent uses
        // 25 for web/chat providers and unlimited for native API providers,
        // where compaction keeps the transcript inside the model window.
        int  max_turns     = 25;
        bool max_turns_set = false;
        // Protocol-only mode: answer each prompt with its own text and no model.
        // Used by the round-trip test and for debugging an editor integration.
        bool echo          = false;
        // Chain mode: interpret each prompt as a Dana prompt chain, building a
        // context and running `.ai.*`/`.chat.*` actors. No provider is opened.
        bool chain         = false;
    };

    // Parse `--acp-agent [--yes] [--provider NAME] [--chain] [--max-turns N]
    // [--max-content-bytes N] [--echo] [-- PROVIDER-ARGS...]` and run the stdio
    // loop until stdin closes. Returns a process exit code.
    int run_stdio_agent(int argc, char** argv);

} // namespace dana::acp
