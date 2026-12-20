#include "async_process.hpp"

#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <stdexcept>
#include <sys/epoll.h>
#include <sys/wait.h>
#include <unistd.h>

namespace dana::async {

    namespace {

        void set_nonblocking(int const fd) {
            int const flags = ::fcntl(fd, F_GETFL, 0);
            if (flags >= 0) {
                ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
            }
        }

        void close_fd(int& fd) {
            if (fd >= 0) {
                ::close(fd);
                fd = -1;
            }
        }

        bool write_all_blocking(int const fd, std::string_view const data) {
            std::size_t offset = 0;
            while (offset < data.size()) {
                auto const written = ::write(fd, data.data() + offset, data.size() - offset);
                if (written > 0) {
                    offset += static_cast<std::size_t>(written);
                    continue;
                }
                if (written < 0 && errno == EINTR) {
                    continue;
                }
                return false;
            }
            return true;
        }

        std::optional<std::string> read_blocking(int& fd) {
            if (fd < 0) {
                return std::nullopt;
            }
            for (;;) {
                pollfd pfd{.fd = fd, .events = POLLIN, .revents = 0};
                int const ready = ::poll(&pfd, 1, -1);
                if (ready < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    close_fd(fd);
                    return std::nullopt;
                }
                std::array<char, 8192> buffer{};
                auto const n = ::read(fd, buffer.data(), buffer.size());
                if (n > 0) {
                    return std::string(buffer.data(), static_cast<std::size_t>(n));
                }
                if (n == 0) {
                    close_fd(fd);
                    return std::nullopt;
                }
                if (errno != EINTR) {
                    close_fd(fd);
                    return std::nullopt;
                }
            }
        }

        int decode_status(int const status) noexcept {
            if (status < 0) {
                return -1;
            }
            if (WIFEXITED(status)) {
                return WEXITSTATUS(status);
            }
            if (WIFSIGNALED(status)) {
                return 128 + WTERMSIG(status);
            }
            return -1;
        }

    } // namespace

    process_handle::process_handle(process_handle&& other) noexcept
      : m_executor(std::exchange(other.m_executor, nullptr)),
        m_pid(std::exchange(other.m_pid, -1)),
        m_stdin_fd(std::exchange(other.m_stdin_fd, -1)),
        m_out_fd(std::exchange(other.m_out_fd, -1)),
        m_err_fd(std::exchange(other.m_err_fd, -1)),
        m_exit_code(std::exchange(other.m_exit_code, 0)),
        m_waited(std::exchange(other.m_waited, true)),
        m_timed_out(std::exchange(other.m_timed_out, false)),
        m_timeout(std::exchange(other.m_timeout, std::chrono::milliseconds{0})),
        m_timeout_timer(std::exchange(other.m_timeout_timer, 0)),
        m_cancel_sub(std::move(other.m_cancel_sub)) {}

    process_handle& process_handle::operator=(process_handle&& other) noexcept {
        if (this != &other) {
            release();
            m_executor      = std::exchange(other.m_executor, nullptr);
            m_pid           = std::exchange(other.m_pid, -1);
            m_stdin_fd      = std::exchange(other.m_stdin_fd, -1);
            m_out_fd        = std::exchange(other.m_out_fd, -1);
            m_err_fd        = std::exchange(other.m_err_fd, -1);
            m_exit_code     = std::exchange(other.m_exit_code, 0);
            m_waited        = std::exchange(other.m_waited, true);
            m_timed_out     = std::exchange(other.m_timed_out, false);
            m_timeout       = std::exchange(other.m_timeout, std::chrono::milliseconds{0});
            m_timeout_timer = std::exchange(other.m_timeout_timer, 0);
            m_cancel_sub    = std::move(other.m_cancel_sub);
        }
        return *this;
    }

    process_handle::~process_handle() {
        release();
    }

    void process_handle::release() {
        close_fd(m_stdin_fd);
        close_fd(m_out_fd);
        close_fd(m_err_fd);
        if (m_executor != nullptr && m_timeout_timer != 0) {
            m_executor->cancel_timer(m_timeout_timer);
            m_timeout_timer = 0;
        }
        m_cancel_sub.reset();
        if (m_pid > 0 && !m_waited) {
            ::kill(m_pid, SIGKILL);
            int status = 0;
            ::waitpid(m_pid, &status, 0);
            m_waited = true;
        }
        m_pid = -1;
    }

    void process_handle::kill(int const sig) {
        if (m_pid > 0 && !m_waited) {
            ::kill(m_pid, sig);
        }
    }

    void process_handle::close_stdin() {
        close_fd(m_stdin_fd);
    }

    co_task<void> process_handle::write_stdin(std::string data) {
        if (m_stdin_fd < 0) {
            co_return;
        }
        if (m_executor != nullptr && !m_executor->immediate()) {
            // Small writes fit the pipe buffer; keep the implementation simple
            // and deterministic by writing synchronously before closing. Larger
            // callers can write in chunks.
            (void) write_all_blocking(m_stdin_fd, data);
            close_stdin();
            co_return;
        }
        (void) write_all_blocking(m_stdin_fd, data);
        close_stdin();
    }

    co_task<std::optional<std::string>> process_handle::read_fd(int& fd) {
        if (fd < 0) {
            co_return std::nullopt;
        }
        if (m_executor == nullptr || m_executor->immediate()) {
            co_return read_blocking(fd);
        }
        for (;;) {
            std::array<char, 8192> buffer{};
            auto const             n = ::read(fd, buffer.data(), buffer.size());
            if (n > 0) {
                co_return std::string(buffer.data(), static_cast<std::size_t>(n));
            }
            if (n == 0) {
                close_fd(fd);
                co_return std::nullopt;
            }
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                close_fd(fd);
                co_return std::nullopt;
            }
            if (errno == EINTR) {
                continue;
            }
            auto const events = co_await wait_fd(*m_executor, fd, EPOLLIN | EPOLLHUP | EPOLLERR);
            if ((events & (EPOLLERR | EPOLLHUP)) != 0 && (events & EPOLLIN) == 0) {
                close_fd(fd);
                co_return std::nullopt;
            }
        }
    }

    co_task<std::optional<std::string>> process_handle::read_stdout() {
        return read_fd(m_out_fd);
    }

    co_task<std::optional<std::string>> process_handle::read_stderr() {
        return read_fd(m_err_fd);
    }

    void process_handle::finish_wait(int const status) {
        m_exit_code = m_timed_out ? -1 : decode_status(status);
        m_waited    = true;
        if (m_executor != nullptr && m_timeout_timer != 0) {
            m_executor->cancel_timer(m_timeout_timer);
            m_timeout_timer = 0;
        }
        m_cancel_sub.reset();
        close_stdin();
    }

    co_task<int> process_handle::wait() {
        if (m_pid <= 0) {
            co_return m_exit_code;
        }
        if (m_waited) {
            co_return m_exit_code;
        }
        if (m_executor != nullptr && !m_executor->immediate()) {
            if (m_timeout.count() > 0) {
                m_timeout_timer = m_executor->schedule_timer(
                  std::chrono::steady_clock::now() + m_timeout,
                  [this] {
                      m_timed_out = true;
                      kill(SIGKILL);
                  });
            }
            co_await wait_child(*m_executor, m_pid);
        }
        int status = 0;
        if (::waitpid(m_pid, &status, 0) < 0) {
            status = -1;
        }
        finish_wait(status);
        co_return m_exit_code;
    }

    co_task<process_handle> spawn_process(executor& exec, process_options options) {
        if (options.argv.empty()) {
            throw std::runtime_error("spawn_process: empty argv");
        }
        std::array<int, 2> in_pipe{-1, -1};
        std::array<int, 2> out_pipe{-1, -1};
        std::array<int, 2> err_pipe{-1, -1};
        if (::pipe2(in_pipe.data(), O_CLOEXEC) != 0 || ::pipe2(out_pipe.data(), O_CLOEXEC) != 0 ||
            ::pipe2(err_pipe.data(), O_CLOEXEC) != 0)
        {
            for (int* fd : {&in_pipe[0], &in_pipe[1], &out_pipe[0], &out_pipe[1], &err_pipe[0], &err_pipe[1]}) {
                close_fd(*fd);
            }
            throw std::runtime_error(std::string("spawn_process: pipe2: ") + std::strerror(errno));
        }

        std::vector<char*> argv_c;
        argv_c.reserve(options.argv.size() + 1);
        for (auto& arg : options.argv) {
            argv_c.push_back(arg.data());
        }
        argv_c.push_back(nullptr);

        std::vector<char*> envp;
        for (char** entry = ::environ; *entry != nullptr; ++entry) {
            envp.push_back(*entry);
        }
        for (auto& entry : options.env) {
            envp.push_back(entry.data());
        }
        envp.push_back(nullptr);

        pid_t const pid = ::fork();
        if (pid < 0) {
            for (int* fd : {&in_pipe[0], &in_pipe[1], &out_pipe[0], &out_pipe[1], &err_pipe[0], &err_pipe[1]}) {
                close_fd(*fd);
            }
            throw std::runtime_error(std::string("spawn_process: fork: ") + std::strerror(errno));
        }
        if (pid == 0) {
            ::dup2(in_pipe[0], STDIN_FILENO);
            ::dup2(out_pipe[1], STDOUT_FILENO);
            if (options.merge_stderr) {
                ::dup2(out_pipe[1], STDERR_FILENO);
            } else {
                ::dup2(err_pipe[1], STDERR_FILENO);
            }
            ::close(in_pipe[0]);
            ::close(in_pipe[1]);
            ::close(out_pipe[0]);
            ::close(out_pipe[1]);
            ::close(err_pipe[0]);
            ::close(err_pipe[1]);
            ::execvpe(argv_c.at(0), argv_c.data(), envp.data());
            _exit(127);
        }

        close_fd(in_pipe[0]);
        close_fd(out_pipe[1]);
        close_fd(err_pipe[1]);

        process_handle handle;
        handle.m_executor = &exec;
        handle.m_pid      = pid;
        handle.m_stdin_fd = in_pipe[1];
        handle.m_out_fd   = out_pipe[0];
        handle.m_err_fd   = err_pipe[0];
        set_nonblocking(handle.m_out_fd);
        set_nonblocking(handle.m_err_fd);
        set_nonblocking(handle.m_stdin_fd);

        if (options.stdin_data.empty()) {
            handle.close_stdin();
        } else {
            (void) write_all_blocking(handle.m_stdin_fd, options.stdin_data);
            handle.close_stdin();
        }

        if (options.cancel.valid()) {
            handle.m_cancel_sub = cancel_subscription{
              options.cancel,
              [pid] {
                  ::kill(pid, SIGKILL);
              }};
        }
        handle.m_timeout = options.timeout;
        co_return std::move(handle);
    }

} // namespace dana::async
