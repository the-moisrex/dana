#include "batch_executor.hpp"

#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>

namespace dana {

    namespace {

        segment_outcome failure_result(std::string message) {
            segment_outcome outcome;
            outcome.err       = std::move(message);
            outcome.failed    = true;
            outcome.exit_code = 1;
            return outcome;
        }

        void write_segment(int const fd, segment_outcome const& outcome) {
            std::string const blob   = encode_outcome(outcome);
            std::size_t       offset = 0;
            while (offset < blob.size()) {
                auto const n = ::write(fd, blob.data() + offset, blob.size() - offset);
                if (n < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    return;
                }
                if (n == 0) {
                    return;
                }
                offset += static_cast<std::size_t>(n);
            }
        }

        std::string child_status_note(int const status) {
            if (WIFSIGNALED(status)) {
                return " (terminated by signal " + std::to_string(WTERMSIG(status)) + ")";
            }
            if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {
                return " (exit status " + std::to_string(WEXITSTATUS(status)) + ")";
            }
            return {};
        }

    } // namespace

    std::vector<segment_outcome> inline_batch_executor::run(std::span<batch_job const> const jobs) {
        std::vector<segment_outcome> outcomes;
        outcomes.reserve(jobs.size());
        for (auto const& job : jobs) {
            if (job.has_precomputed) {
                outcomes.push_back(job.precomputed);
            } else if (job.run) {
                outcomes.push_back(job.run());
            } else {
                outcomes.emplace_back();
            }
        }
        return outcomes;
    }

    std::vector<segment_outcome> fork_batch_executor::run(std::span<batch_job const> const jobs) {
        std::size_t const                  size = jobs.size();
        std::vector<segment_outcome>       outcomes(size);
        std::vector<int>                   read_fds(size, -1);
        std::vector<pid_t>                 children(size, -1);

        // Fork every job before reading anything: a prompt must never fork from
        // a multi-threaded parent, and forking up front keeps each child
        // single-threaded for the `process::command` calls it makes.
        for (std::size_t i = 0; i < size; ++i) {
            if (jobs[i].has_precomputed) {
                outcomes.at(i) = jobs[i].precomputed;
                continue;
            }
            std::array<int, 2> fds{};
            if (::pipe2(fds.data(), O_CLOEXEC) != 0) {
                outcomes.at(i) = failure_result("prompt: pipe failed: " + std::string(std::strerror(errno)) + "\n");
                continue;
            }
            pid_t const pid = ::fork();
            if (pid == 0) {
                ::close(fds.at(0));
                auto const outcome = jobs[i].run ? jobs[i].run() : segment_outcome{};
                write_segment(fds[1], outcome);
                ::close(fds[1]);
                ::_exit(0);
            }
            if (pid < 0) {
                ::close(fds.at(0));
                ::close(fds[1]);
                outcomes.at(i) = failure_result("prompt: fork failed: " + std::string(std::strerror(errno)) + "\n");
                continue;
            }
            ::close(fds[1]);
            read_fds.at(i) = fds.at(0);
            children.at(i) = pid;
        }

        auto const blobs = drain_all(read_fds);
        for (std::size_t i = 0; i < size; ++i) {
            if (children.at(i) < 0) {
                continue;
            }
            int status = 0;
            ::waitpid(children.at(i), &status, 0);
            if (auto decoded = decode_outcome(blobs.at(i))) {
                outcomes.at(i) = std::move(*decoded);
            } else {
                outcomes.at(i) =
                  failure_result("prompt " + std::string(jobs[i].name) + ": parallel child produced no result" +
                                 child_status_note(status) + "\n");
            }
        }
        return outcomes;
    }

    batch_executor& default_batch_executor() {
        static fork_batch_executor instance;
        return instance;
    }

} // namespace dana
