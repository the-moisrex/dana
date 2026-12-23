#pragma once

// In-process chain execution.
//
// `run_chain` owns one complete `prompt ...` invocation: prompt-file/function
// expansion, chain parsing, planning, batch execution, sinks, history,
// finalizers and exit hooks. It writes through a `chain_output` sink and carries
// session state, callbacks and cancellation in a `chain_scope`, so ACP turns and
// nested `.exec`/`.each` bodies never need a child `prompt` process or
// environment-variable plumbing.

#include "chain_scope.hpp"
#include "facts.hpp"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    struct [[nodiscard]] chain_output {
        std::function<void(std::string_view)> write_stdout;
        std::function<void(std::string_view)> write_stderr;
        std::function<void(std::string_view)> copy_clipboard;
    };

    struct [[nodiscard]] chain_request {
        // Tokens after the program name (what `main` receives as argv[1..]).
        std::vector<std::string> tokens;
        std::string              program = "prompt";
        // Piped stdin. `has_stdin` distinguishes an empty pipe from a terminal.
        std::string stdin_text;
        bool        has_stdin = false;
        // Seed facts (e.g. the ACP session's cross-turn facts).
        facts inherited_facts;
        bool  expand_prompt_files = true;
        bool  record_history      = true;
        // Non-owning; when null the runner creates a local top-level scope.
        chain_scope* scope        = nullptr;
        chain_output output;
    };

    struct [[nodiscard]] chain_run_result {
        int   exit_code = 0;
        facts effective_facts; // effective facts after the run
        bool  incomplete = false;
        bool  cancelled  = false;
    };

    [[nodiscard]] chain_run_result run_chain(chain_request request);

} // namespace dana
