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
                ::fcntl(fd,
                        F_SETFL,
                        static_cast<int>(static_cast<unsigned>(flags) | static_cast<unsigned>(O_NONBLOCK)));
            }
        }

        void close_fd(int& fd) {
            if (fd >= 0) {
                ::close(fd);
                fd = -1;
            }
        }

        void close_pipe(std::array<int, 2>& pipe) {
            close_fd(pipe.at(0));
            close_fd(pipe.at(1));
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
                pollfd    pfd{.fd = fd, .events = POLLIN, .revents = 0};
                int const ready = ::poll(&pfd, 1, -1);
                if (ready < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    close_fd(fd);
                    return std::nullopt;
                }
                std::array<char, 8192> buffer{};
                auto const             n = ::read(fd, buffer.data(), buffer.size());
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

    struct process_state {
        executor*                 exec      = nullptr;
        pid_t                     pid       = -1;
        int                       stdin_fd  = -1;
        int                       out_fd    = -1;
        int                       err_fd    = -1;
        int                       exit_code = 0;
        bool                      waited    = false;
        bool                      timed_out = false;
        bool                      cancelled = false;
        bool                      stopped   = false;
        std::chrono::milliseconds timeout{0};
        cancel_token              cancel;
        cancel_subscription       cancel_sub;
        std::string               stdin_data;
        std::size_t               stdin_offset   = 0;
        std::uint64_t             timeout_timer  = 0;
        std::uint64_t             cancel_timer   = 0;
        bool                      stdin_watching = false;

        void stop_timers() {
            if (exec != nullptr) {
                if (timeout_timer != 0) {
                    exec->cancel_timer(timeout_timer);
                    timeout_timer = 0;
                }
                if (cancel_timer != 0) {
                    exec->cancel_timer(cancel_timer);
                    cancel_timer = 0;
                }
            }
        }

        void stop_stdin() {
            if (stdin_watching && exec != nullptr && stdin_fd >= 0) {
                exec->unwatch_fd(stdin_fd);
            }
            stdin_watching = false;
            close_fd(stdin_fd);
        }

        void close_all() {
            stop_stdin();
            close_fd(out_fd);
            close_fd(err_fd);
        }
    };

    namespace {

        void arm_stdin_writer(std::shared_ptr<process_state> const& state) {
            if (!state || state->stopped || state->stdin_fd < 0) {
                return;
            }
            if (state->stdin_offset >= state->stdin_data.size()) {
                state->stop_stdin();
                return;
            }
            if (state->exec == nullptr || state->exec->immediate()) {
                (void) write_all_blocking(state->stdin_fd,
                                          std::string_view(state->stdin_data).substr(state->stdin_offset));
                state->stdin_offset = state->stdin_data.size();
                state->stop_stdin();
                return;
            }
            if (state->stdin_watching) {
                return;
            }
            state->stdin_watching                   = true;
            std::weak_ptr<process_state> const weak = state;
            state->exec->watch_fd(state->stdin_fd, EPOLLOUT, [weak](std::uint32_t const revents) {
                auto const locked = weak.lock();
                if (!locked || locked->stopped || locked->stdin_fd < 0) {
                    return;
                }
                if ((revents & (EPOLLERR | EPOLLHUP)) != 0 && (revents & EPOLLOUT) == 0) {
                    locked->stop_stdin();
                    return;
                }
                while (locked->stdin_offset < locked->stdin_data.size()) {
                    auto const n = ::write(locked->stdin_fd,
                                           locked->stdin_data.data() + locked->stdin_offset,
                                           locked->stdin_data.size() - locked->stdin_offset);
                    if (n > 0) {
                        locked->stdin_offset += static_cast<std::size_t>(n);
                        continue;
                    }
                    if (n < 0 && errno == EINTR) {
                        continue;
                    }
                    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                        return;
                    }
                    locked->stop_stdin();
                    return;
                }
                locked->stop_stdin();
            });
        }

        void finish_wait(std::shared_ptr<process_state> const& state, int const status) {
            state->exit_code = state->timed_out ? -1 : decode_status(status);
            state->waited    = true;
            state->stop_timers();
            state->cancel_sub.reset();
            state->stop_stdin();
        }

        std::optional<std::string> read_blocking_state(std::shared_ptr<process_state> const& state, bool const err) {
            int& fd = err ? state->err_fd : state->out_fd;
            if (fd < 0) {
                return std::nullopt;
            }
            return read_blocking(fd);
        }

    } // namespace

    process_handle::process_handle() = default;

    process_handle::process_handle(process_handle&& other) noexcept : m_state(std::move(other.m_state)) {}

    process_handle& process_handle::operator=(process_handle&& other) noexcept {
        if (this != &other) {
            m_state = std::move(other.m_state);
        }
        return *this;
    }

    process_handle::~process_handle() {
        if (!m_state) {
            return;
        }
        auto const state = std::move(m_state);
        state->stopped   = true;
        state->stop_timers();
        state->cancel_sub.reset();
        state->close_all();
        if (state->pid > 0 && !state->waited) {
            ::kill(state->pid, SIGKILL);
            int status = 0;
            ::waitpid(state->pid, &status, 0);
            state->waited = true;
        }
        state->pid = -1;
    }

    void process_handle::kill(int const sig) {
        if (m_state && m_state->pid > 0 && !m_state->waited) {
            ::kill(m_state->pid, sig);
        }
    }

    void process_handle::close_stdin() {
        if (m_state) {
            m_state->stop_stdin();
        }
    }

    co_task<void> process_handle::write_stdin(std::string data) {
        if (!m_state || m_state->stopped || m_state->stdin_fd < 0) {
            co_return;
        }
        if (m_state->stdin_offset < m_state->stdin_data.size()) {
            // Preserve any unwritten prefix from the initial stdin_data.
            m_state->stdin_data += data;
        } else {
            m_state->stdin_data   = std::move(data);
            m_state->stdin_offset = 0;
        }
        auto const state = m_state;
        arm_stdin_writer(state);
        if (state->exec != nullptr && !state->exec->immediate()) {
            // Let the event loop drive the write; the watcher closes stdin at EOF.
            co_return;
        }
        co_return;
    }

    co_task<std::optional<std::string>> process_handle::read_stdout() {
        auto const state = m_state;
        if (!state || state->stopped) {
            co_return std::nullopt;
        }
        if (state->exec == nullptr || state->exec->immediate()) {
            co_return read_blocking_state(state, false);
        }
        for (;;) {
            if (state->out_fd < 0) {
                co_return std::nullopt;
            }
            std::array<char, 8192> buffer{};
            auto const             n = ::read(state->out_fd, buffer.data(), buffer.size());
            if (n > 0) {
                co_return std::string(buffer.data(), static_cast<std::size_t>(n));
            }
            if (n == 0) {
                close_fd(state->out_fd);
                co_return std::nullopt;
            }
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                close_fd(state->out_fd);
                co_return std::nullopt;
            }
            if (errno == EINTR) {
                continue;
            }
            auto const events = co_await wait_fd(*state->exec, state->out_fd, EPOLLIN | EPOLLHUP | EPOLLERR);
            if ((events & (EPOLLERR | EPOLLHUP)) != 0 && (events & EPOLLIN) == 0) {
                close_fd(state->out_fd);
                co_return std::nullopt;
            }
        }
    }

    co_task<std::optional<std::string>> process_handle::read_stderr() {
        auto const state = m_state;
        if (!state || state->stopped) {
            co_return std::nullopt;
        }
        if (state->exec == nullptr || state->exec->immediate()) {
            co_return read_blocking_state(state, true);
        }
        for (;;) {
            if (state->err_fd < 0) {
                co_return std::nullopt;
            }
            std::array<char, 8192> buffer{};
            auto const             n = ::read(state->err_fd, buffer.data(), buffer.size());
            if (n > 0) {
                co_return std::string(buffer.data(), static_cast<std::size_t>(n));
            }
            if (n == 0) {
                close_fd(state->err_fd);
                co_return std::nullopt;
            }
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                close_fd(state->err_fd);
                co_return std::nullopt;
            }
            if (errno == EINTR) {
                continue;
            }
            auto const events = co_await wait_fd(*state->exec, state->err_fd, EPOLLIN | EPOLLHUP | EPOLLERR);
            if ((events & (EPOLLERR | EPOLLHUP)) != 0 && (events & EPOLLIN) == 0) {
                close_fd(state->err_fd);
                co_return std::nullopt;
            }
        }
    }

    co_task<int> process_handle::wait() {
        auto const state = m_state;
        if (!state || state->pid <= 0) {
            co_return state ? state->exit_code : 0;
        }
        if (state->waited) {
            co_return state->exit_code;
        }
        if (state->exec != nullptr && !state->exec->immediate()) {
            co_await wait_child(*state->exec, state->pid);
        }
        int status = 0;
        if (::waitpid(state->pid, &status, 0) < 0) {
            status = -1;
        }
        finish_wait(state, status);
        co_return state->exit_code;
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
            close_pipe(in_pipe);
            close_pipe(out_pipe);
            close_pipe(err_pipe);
            throw std::runtime_error(std::string("spawn_process: pipe2: ") + std::strerror(errno));
        }

        std::vector<char*> argv_c;
        argv_c.reserve(options.argv.size() + 1);
        for (auto& arg : options.argv) {
            argv_c.push_back(arg.data());
        }
        argv_c.push_back(nullptr);

        std::vector<char*> envp;
        for (char* const* entry = ::environ; *entry != nullptr; ++entry) {
            envp.push_back(*entry);
        }
        for (auto& entry : options.env) {
            envp.push_back(entry.data());
        }
        envp.push_back(nullptr);

        pid_t const pid = ::fork();
        if (pid < 0) {
            close_pipe(in_pipe);
            close_pipe(out_pipe);
            close_pipe(err_pipe);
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

        auto state      = std::make_shared<process_state>();
        state->exec     = &exec;
        state->pid      = pid;
        state->stdin_fd = in_pipe[1];
        state->out_fd   = out_pipe[0];
        state->err_fd   = err_pipe[0];
        state->timeout  = options.timeout;
        state->cancel   = options.cancel;
        set_nonblocking(state->stdin_fd);
        set_nonblocking(state->out_fd);
        set_nonblocking(state->err_fd);

        if (options.stdin_data.empty()) {
            state->stop_stdin();
        } else {
            state->stdin_data = std::move(options.stdin_data);
            arm_stdin_writer(state);
        }

        if (options.cancel.valid()) {
            state->cancel_sub = cancel_subscription{options.cancel, [pid] {
                                                        ::kill(pid, SIGKILL);
                                                    }};
        }

        if (!exec.immediate()) {
            if (state->timeout.count() > 0) {
                state->timeout_timer = exec.schedule_timer(std::chrono::steady_clock::now() + state->timeout, [state] {
                    if (state->stopped || state->waited) {
                        return;
                    }
                    state->timed_out = true;
                    ::kill(state->pid, SIGKILL);
                });
            }
            auto const                                 poll_cancel = std::make_shared<std::function<void()>>();
            std::weak_ptr<std::function<void()>> const weak_poll   = poll_cancel;
            *poll_cancel                                           = [state, weak_poll] {
                if (state->stopped || state->waited) {
                    return;
                }
                if (state->cancel.cancelled()) {
                    state->cancelled = true;
                    ::kill(state->pid, SIGKILL);
                    return;
                }
                if (state->exec != nullptr) {
                    state->cancel_timer = state->exec->schedule_timer(
                      std::chrono::steady_clock::now() + std::chrono::milliseconds(25),
                      [weak_poll] {
                          if (auto const locked = weak_poll.lock()) {
                              (*locked)();
                          }
                      });
                }
            };
            state->cancel_timer =
              exec.schedule_timer(std::chrono::steady_clock::now() + std::chrono::milliseconds(25), [poll_cancel] {
                  (*poll_cancel)();
              });
        }

        process_handle handle;
        handle.m_state = std::move(state);
        co_return std::move(handle);
    }

    pid_t process_handle::pid() const noexcept {
        return m_state ? m_state->pid : -1;
    }

    bool process_handle::running() const noexcept {
        return m_state && m_state->pid > 0 && !m_state->waited;
    }

    int process_handle::exit_code() const noexcept {
        return m_state ? m_state->exit_code : 0;
    }

    bool process_handle::timed_out() const noexcept {
        return m_state && m_state->timed_out;
    }

    bool process_handle::cancelled() const noexcept {
        return m_state && m_state->cancelled;
    }

} // namespace dana::async
