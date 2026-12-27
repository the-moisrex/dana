#include "executor.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

namespace dana {

    namespace {

        constexpr std::size_t kMaxEvents = 64;

        bool pidfd_available() noexcept {
#ifdef SYS_pidfd_open
            return true;
#else
            return false;
#endif
        }

        int open_pidfd(pid_t pid) noexcept {
#ifdef SYS_pidfd_open
            return static_cast<int>(::syscall(SYS_pidfd_open, pid, 0U));
#else
            (void) pid;
            return -1;
#endif
        }

        bool child_exited(pid_t pid) noexcept {
            siginfo_t info{};
            int const rc = ::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT);
            return rc == 0 && info.si_pid == pid;
        }

    } // namespace

    // ---- inline_executor ---------------------------------------------------

    void inline_executor::schedule(std::coroutine_handle<> handle) {
        if (handle) {
            m_ready.push_back(handle);
        }
    }

    void inline_executor::run() {
        m_stopped = false;
        while (!m_stopped && !m_ready.empty()) {
            auto const handle = m_ready.front();
            m_ready.pop_front();
            if (handle && !handle.done()) {
                handle.resume();
            }
        }
    }

    void inline_executor::stop() {
        m_stopped = true;
    }

    std::uint64_t inline_executor::schedule_timer(std::chrono::steady_clock::time_point /*deadline*/,
                                                  std::function<void()> callback) {
        if (callback) {
            callback();
        }
        return 0;
    }

    void inline_executor::cancel_timer(std::uint64_t /*id*/) {}

    void inline_executor::watch_fd(int /*fd*/, std::uint32_t /*events*/, std::function<void(std::uint32_t)> callback) {
        if (callback) {
            callback(0);
        }
    }

    void inline_executor::unwatch_fd(int /*fd*/) {}

    void inline_executor::watch_child(pid_t /*pid*/, std::function<void()> callback) {
        if (callback) {
            callback();
        }
    }

    void inline_executor::unwatch_child(pid_t /*pid*/) {}

    // ---- event_loop_executor ----------------------------------------------

    event_loop_executor::event_loop_executor() : m_epoll_fd(::epoll_create1(EPOLL_CLOEXEC)) {
        if (m_epoll_fd < 0) {
            throw std::runtime_error(std::string("epoll_create1: ") + std::strerror(errno));
        }
        m_wake_fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (m_wake_fd < 0) {
            ::close(m_epoll_fd);
            m_epoll_fd = -1;
            throw std::runtime_error(std::string("eventfd: ") + std::strerror(errno));
        }
        epoll_event event{};
        event.events  = EPOLLIN;
        event.data.fd = m_wake_fd;
        if (::epoll_ctl(m_epoll_fd, EPOLL_CTL_ADD, m_wake_fd, &event) != 0) {
            ::close(m_wake_fd);
            ::close(m_epoll_fd);
            m_wake_fd  = -1;
            m_epoll_fd = -1;
            throw std::runtime_error(std::string("epoll_ctl: ") + std::strerror(errno));
        }
    }

    event_loop_executor::~event_loop_executor() {
        for (auto const& child : m_children) {
            if (child.pidfd >= 0) {
                ::close(child.pidfd);
            }
        }
        if (m_wake_fd >= 0) {
            ::close(m_wake_fd);
        }
        if (m_epoll_fd >= 0) {
            ::close(m_epoll_fd);
        }
    }

    void event_loop_executor::wake() const {
        if (m_wake_fd < 0) {
            return;
        }
        std::uint64_t const one = 1;
        auto const          rc  = ::write(m_wake_fd, &one, sizeof(one));
        (void) rc;
    }

    void event_loop_executor::drain_wake() const {
        std::uint64_t value = 0;
        while (::read(m_wake_fd, &value, sizeof(value)) > 0) {}
    }

    void event_loop_executor::schedule(std::coroutine_handle<> handle) {
        if (handle) {
            m_ready.push_back(handle);
            wake();
        }
    }

    void event_loop_executor::stop() {
        m_stopped = true;
        wake();
    }

    std::uint64_t event_loop_executor::schedule_timer(std::chrono::steady_clock::time_point deadline,
                                                      std::function<void()>                 callback) {
        auto const id = m_next_timer_id++;
        m_timers.push_back(timer_entry{.id = id, .deadline = deadline, .callback = std::move(callback)});
        wake();
        return id;
    }

    void event_loop_executor::cancel_timer(std::uint64_t const id) {
        if (id == 0) {
            return;
        }
        std::erase_if(m_timers, [id](timer_entry const& entry) {
            return entry.id == id;
        });
    }

    void event_loop_executor::watch_fd(
      int const                          fd,
      std::uint32_t const                events,
      std::function<void(std::uint32_t)> callback) {
        epoll_event event{};
        event.events  = events;
        event.data.fd = fd;
        if (::epoll_ctl(m_epoll_fd, EPOLL_CTL_ADD, fd, &event) != 0) {
            if (errno != EEXIST || ::epoll_ctl(m_epoll_fd, EPOLL_CTL_MOD, fd, &event) != 0) {
                throw std::runtime_error(std::string("epoll_ctl: ") + std::strerror(errno));
            }
        }
        for (auto& entry : m_fd_callbacks) {
            if (entry.first == fd) {
                entry.second = std::move(callback);
                return;
            }
        }
        m_fd_callbacks.emplace_back(fd, std::move(callback));
    }

    void event_loop_executor::unwatch_fd(int const fd) {
        ::epoll_ctl(m_epoll_fd, EPOLL_CTL_DEL, fd, nullptr);
        std::erase_if(m_fd_callbacks, [fd](auto const& entry) {
            return entry.first == fd;
        });
    }

    void event_loop_executor::watch_child(pid_t const pid, std::function<void()> callback) {
        for (auto& entry : m_children) {
            if (entry.pid == pid) {
                entry.callback = std::move(callback);
                return;
            }
        }
        child_entry entry{.pid = pid, .callback = std::move(callback)};
        if (pidfd_available()) {
            entry.pidfd = open_pidfd(pid);
        }
        if (entry.pidfd >= 0) {
            epoll_event event{};
            event.events  = EPOLLIN;
            event.data.fd = entry.pidfd;
            if (::epoll_ctl(m_epoll_fd, EPOLL_CTL_ADD, entry.pidfd, &event) == 0) {
                // Map the pidfd to the child entry via the fd callback table.
                m_fd_callbacks.emplace_back(entry.pidfd, [this, pid](std::uint32_t) {
                    handle_child_exit(pid);
                });
                m_children.push_back(std::move(entry));
                return;
            }
            ::close(entry.pidfd);
            entry.pidfd = -1;
        }
        // Fallback: poll with a timer. `waitid(...WNOWAIT)` observes exit without
        // reaping so `waitpid` in the caller still gets the status.
        entry.poll_timer = schedule_timer(std::chrono::steady_clock::now() + std::chrono::milliseconds(5), [this, pid] {
            handle_child_exit(pid);
        });
        m_children.push_back(std::move(entry));
    }

    void event_loop_executor::unwatch_child(pid_t const pid) {
        for (auto it = m_children.begin(); it != m_children.end(); ++it) {
            if (it->pid != pid) {
                continue;
            }
            if (it->pidfd >= 0) {
                unwatch_fd(it->pidfd);
                ::close(it->pidfd);
            }
            if (it->poll_timer != 0) {
                cancel_timer(it->poll_timer);
            }
            m_children.erase(it);
            return;
        }
    }

    void event_loop_executor::handle_child_exit(pid_t const pid) {
        for (auto it = m_children.begin(); it != m_children.end(); ++it) {
            if (it->pid != pid) {
                continue;
            }
            if (it->pidfd >= 0) {
                if (!child_exited(pid)) {
                    // pidfd may be readable before waitid reports; retry shortly.
                    return;
                }
                unwatch_fd(it->pidfd);
                ::close(it->pidfd);
                it->pidfd = -1;
            } else if (!child_exited(pid)) {
                it->poll_timer =
                  schedule_timer(std::chrono::steady_clock::now() + std::chrono::milliseconds(5), [this, pid] {
                      handle_child_exit(pid);
                  });
                return;
            }
            auto const callback = std::move(it->callback);
            m_children.erase(it);
            if (callback) {
                callback();
            }
            return;
        }
    }

    void event_loop_executor::process_ready() {
        std::deque<std::coroutine_handle<>> batch;
        batch.swap(m_ready);
        while (!m_stopped && !batch.empty()) {
            auto const handle = batch.front();
            batch.pop_front();
            if (handle && !handle.done()) {
                handle.resume();
            }
        }
    }

    void event_loop_executor::process_timers() {
        auto const                         now = std::chrono::steady_clock::now();
        std::vector<std::function<void()>> due;
        for (auto it = m_timers.begin(); it != m_timers.end();) {
            if (it->deadline <= now) {
                due.push_back(std::move(it->callback));
                it = m_timers.erase(it);
            } else {
                ++it;
            }
        }
        for (auto const& callback : due) {
            if (callback) {
                callback();
            }
        }
    }

    int event_loop_executor::next_timeout_ms() const {
        if (m_timers.empty()) {
            return -1;
        }
        auto const now  = std::chrono::steady_clock::now();
        auto       best = m_timers.front().deadline;
        for (auto const& entry : m_timers) {
            if (entry.deadline < best) {
                best = entry.deadline;
            }
        }
        if (best <= now) {
            return 0;
        }
        auto const ms = std::chrono::duration_cast<std::chrono::milliseconds>(best - now).count();
        return ms > 2'147'483'647LL ? 2'147'483'647 : static_cast<int>(ms);
    }

    bool event_loop_executor::has_work() const noexcept {
        return !m_ready.empty() || !m_timers.empty() || !m_fd_callbacks.empty() || !m_children.empty();
    }

    void event_loop_executor::handle_fd_event(int const fd, std::uint32_t const events) {
        // Copy the callback first: it may unwatch the fd.
        std::function<void(std::uint32_t)> callback;
        for (auto const& entry : m_fd_callbacks) {
            if (entry.first == fd) {
                callback = entry.second;
                break;
            }
        }
        if (callback) {
            callback(events);
        }
    }

    void event_loop_executor::run_once(int const timeout_ms) {
        process_ready();
        process_timers();
        if (m_stopped) {
            return;
        }
        std::array<epoll_event, kMaxEvents> events{};
        int const ready = ::epoll_wait(m_epoll_fd, events.data(), static_cast<int>(events.size()), timeout_ms);
        if (ready < 0) {
            if (errno == EINTR) {
                return;
            }
            throw std::runtime_error(std::string("epoll_wait: ") + std::strerror(errno));
        }
        for (int i = 0; i < ready; ++i) {
            int const fd = events.at(static_cast<std::size_t>(i)).data.fd;
            if (fd == m_wake_fd) {
                drain_wake();
                continue;
            }
            handle_fd_event(fd, events.at(static_cast<std::size_t>(i)).events);
        }
        process_timers();
        process_ready();
    }

    void event_loop_executor::run_until_idle() {
        m_stopped = false;
        for (;;) {
            process_ready();
            process_timers();
            if (m_stopped || (m_ready.empty() && next_timeout_ms() != 0)) {
                return;
            }
        }
    }

    void event_loop_executor::run() {
        m_stopped = false;
        m_running = true;
        while (!m_stopped && has_work()) {
            run_once(next_timeout_ms());
        }
        m_running = false;
    }

} // namespace dana
