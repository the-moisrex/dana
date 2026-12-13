#pragma once

// A tiny background-shell supervisor.
//
// A background `cli` call forks `/bin/sh -c <command>` with stdout/stderr
// redirected to a private log file and returns a `shellID` immediately. The
// agent loop polls `poll()` at the start of each step and injects any finished
// job as a `<background-result>` user message, so the model learns about the
// completion without blocking the turn.
//
// The registry is process-local: a job started by one `prompt` process is not
// visible to another. That is enough for the agent loop, which owns both the
// start and the poll. Durable jobs would need the session store; this layer is
// deliberately small so it can be replaced later without touching the tools.

#include <optional>
#include <string>
#include <vector>

namespace dana::background {

    struct job_result {
        std::string id;
        std::string command;
        int         exit_code = 0;
        std::string output;
    };

    // Starts `command` in `workdir`. Returns the job id, or an empty string with
    // `error` set when the fork/redirect fails.
    std::string start(std::string command, std::string const& workdir, std::string& error);

    // Completed jobs since the previous call, oldest first. The job is removed
    // from the registry once returned.
    std::vector<job_result> poll();

    // Blocks until the named job finishes (used by a foreground waiter). Returns
    // nullopt when the id is unknown.
    std::optional<job_result> wait(std::string const& id);

    // True when at least one job is still running.
    bool active();

} // namespace dana::background
