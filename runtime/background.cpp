#include "background.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <sys/wait.h>
#include <system_error>
#include <tuple>
#include <unistd.h>
#include <utility>
#include <vector>

namespace dana::background {

    namespace {

        struct job {
            std::string id;
            std::string command;
            std::string log_path;
            pid_t       pid     = -1;
            bool        settled = false;
            int         status  = 0;
        };

        std::mutex       g_mutex;
        std::vector<job> g_jobs;
        std::uint64_t    g_counter = 0;

        std::string read_log(std::string const& path) {
            std::ifstream in(path, std::ios::binary);
            if (!in.good()) {
                return {};
            }
            return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        }

        int decode_status(int status) {
            if (WIFEXITED(status)) {
                return WEXITSTATUS(status);
            }
            if (WIFSIGNALED(status)) {
                return 128 + WTERMSIG(status);
            }
            return 1;
        }

        // Reap every child that has finished. Caller holds the mutex.
        void reap() {
            for (auto& entry : g_jobs) {
                if (entry.settled || entry.pid <= 0) {
                    continue;
                }
                int         status = 0;
                pid_t const got    = ::waitpid(entry.pid, &status, WNOHANG);
                if (got == entry.pid) {
                    entry.settled = true;
                    entry.status  = decode_status(status);
                } else if (got < 0 && errno == ECHILD) {
                    // Someone else reaped it; treat it as finished.
                    entry.settled = true;
                    entry.status  = 1;
                }
            }
        }

        job_result collect(job const& entry) {
            job_result out;
            out.id        = entry.id;
            out.command   = entry.command;
            out.exit_code = entry.status;
            out.output    = read_log(entry.log_path);
            std::error_code ec;
            std::filesystem::remove(entry.log_path, ec);
            return out;
        }

    } // namespace

    std::string start(std::string command, std::string const& workdir, std::string& error) {
        std::error_code ec;
        auto const      dir = std::filesystem::temp_directory_path(ec);
        if (ec) {
            error = "background: no temporary directory: " + ec.message() + "\n";
            return {};
        }
        std::string       pattern = (dir / "dana-shell-XXXXXX").string();
        std::vector<char> buffer(pattern.begin(), pattern.end());
        buffer.push_back('\0');
        int const fd = ::mkstemp(buffer.data());
        if (fd < 0) {
            error = std::string("background: could not create a log file: ") + std::strerror(errno) + "\n";
            return {};
        }
        std::string const log_path{buffer.data()};

        pid_t const pid = ::fork();
        if (pid < 0) {
            error = std::string("background: fork failed: ") + std::strerror(errno) + "\n";
            ::close(fd);
            std::filesystem::remove(log_path, ec);
            return {};
        }
        if (pid == 0) {
            // Child: no stdin, stdout/stderr into the log, own process group so
            // a terminal signal to the agent does not kill the job.
            ::setsid();
            int const devnull = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
            if (devnull >= 0) {
                ::dup2(devnull, STDIN_FILENO);
                ::close(devnull);
            }
            ::dup2(fd, STDOUT_FILENO);
            ::dup2(fd, STDERR_FILENO);
            ::close(fd);
            if (!workdir.empty()) {
                std::ignore = ::chdir(workdir.c_str());
            }
            ::execl("/bin/sh", "sh", "-c", command.c_str(), static_cast<char*>(nullptr));
            _exit(127);
        }

        ::close(fd);
        job entry;
        entry.command  = std::move(command);
        entry.log_path = log_path;
        entry.pid      = pid;
        {
            std::scoped_lock const lock(g_mutex);
            entry.id = "shell_" + std::to_string(static_cast<std::int64_t>(pid)) + "_" + std::to_string(++g_counter);
            g_jobs.push_back(std::move(entry));
            return g_jobs.back().id;
        }
    }

    std::vector<job_result> poll() {
        std::scoped_lock const lock(g_mutex);
        reap();
        std::vector<job_result> finished;
        for (auto it = g_jobs.begin(); it != g_jobs.end();) {
            if (!it->settled) {
                ++it;
                continue;
            }
            finished.push_back(collect(*it));
            it = g_jobs.erase(it);
        }
        return finished;
    }

    std::optional<job_result> wait(std::string const& id) {
        std::scoped_lock const lock(g_mutex);
        for (auto it = g_jobs.begin(); it != g_jobs.end(); ++it) {
            if (it->id != id) {
                continue;
            }
            if (!it->settled) {
                int status = 0;
                if (::waitpid(it->pid, &status, 0) == it->pid) {
                    it->settled = true;
                    it->status  = decode_status(status);
                }
            }
            auto out = collect(*it);
            g_jobs.erase(it);
            return out;
        }
        return std::nullopt;
    }

    bool active() {
        std::scoped_lock const lock(g_mutex);
        reap();
        return std::ranges::any_of(g_jobs, [](job const& entry) {
            return !entry.settled;
        });
    }

} // namespace dana::background
