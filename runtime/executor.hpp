#pragma once

// Executor seam for async primitives. `inline_executor` completes work
// immediately (tests and the synchronous default); `event_loop_executor` owns a
// single-threaded epoll loop with a ready queue, timer heap, fd readiness and
// child-exit notification. No worker threads are spawned.

#include "cancel.hpp"
#include "co_task.hpp"

#include <chrono>
#include <coroutine>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <sys/types.h>
#include <vector>

namespace dana {

    struct [[nodiscard]] executor {
        executor()          = default;
        virtual ~executor() = default;

        executor(executor const&)            = delete;
        executor& operator=(executor const&) = delete;

        virtual void schedule(std::coroutine_handle<> handle) = 0;
        virtual void run()                                    = 0;
        virtual void stop()                                   = 0;

        [[nodiscard]] virtual bool immediate() const noexcept {
            return false;
        }

        virtual std::uint64_t schedule_timer(std::chrono::steady_clock::time_point deadline,
                                             std::function<void()>                 callback) = 0;
        virtual void          cancel_timer(std::uint64_t id)                                 = 0;

        virtual void watch_fd(int fd, std::uint32_t events, std::function<void(std::uint32_t)> callback) = 0;
        virtual void unwatch_fd(int fd)                                                                  = 0;
        virtual void watch_child(pid_t pid, std::function<void()> callback)                              = 0;
        virtual void unwatch_child(pid_t pid)                                                            = 0;
    };

    struct [[nodiscard]] inline_executor final : executor {
        void schedule(std::coroutine_handle<> handle) override;
        void run() override;
        void stop() override;

        [[nodiscard]] bool immediate() const noexcept override {
            return true;
        }

        std::uint64_t schedule_timer(std::chrono::steady_clock::time_point deadline,
                                     std::function<void()>                 callback) override;
        void          cancel_timer(std::uint64_t id) override;

        void watch_fd(int fd, std::uint32_t events, std::function<void(std::uint32_t)> callback) override;
        void unwatch_fd(int fd) override;
        void watch_child(pid_t pid, std::function<void()> callback) override;
        void unwatch_child(pid_t pid) override;

      private:
        std::deque<std::coroutine_handle<>> m_ready;
        bool                                m_stopped = false;
    };

    struct [[nodiscard]] event_loop_executor final : executor {
        event_loop_executor();
        ~event_loop_executor() override;

        event_loop_executor(event_loop_executor const&)            = delete;
        event_loop_executor& operator=(event_loop_executor const&) = delete;

        void schedule(std::coroutine_handle<> handle) override;
        void run() override;
        void stop() override;

        std::uint64_t schedule_timer(std::chrono::steady_clock::time_point deadline,
                                     std::function<void()>                 callback) override;
        void          cancel_timer(std::uint64_t id) override;

        void watch_fd(int fd, std::uint32_t events, std::function<void(std::uint32_t)> callback) override;
        void unwatch_fd(int fd) override;
        void watch_child(pid_t pid, std::function<void()> callback) override;
        void unwatch_child(pid_t pid) override;

        // Run ready work and due timers without blocking; returns when there is
        // nothing immediately runnable.
        void run_until_idle();
        // Run at most one epoll pass, waiting up to timeout_ms for readiness.
        void run_once(int timeout_ms);

        [[nodiscard]] std::size_t pending_ready() const noexcept {
            return m_ready.size();
        }

        [[nodiscard]] bool has_work() const noexcept;

      private:
        struct timer_entry {
            std::uint64_t                         id = 0;
            std::chrono::steady_clock::time_point deadline;
            std::function<void()>                 callback;
        };

        struct child_entry {
            pid_t                 pid        = -1;
            int                   pidfd      = -1;
            std::uint64_t         poll_timer = 0;
            std::function<void()> callback;
        };

        void              wake() const;
        void              drain_wake() const;
        void              process_ready();
        void              process_timers();
        [[nodiscard]] int next_timeout_ms() const;
        void              handle_fd_event(int fd, std::uint32_t events);
        void              handle_child_exit(pid_t pid);

        int                                                             m_epoll_fd = -1;
        int                                                             m_wake_fd  = -1;
        bool                                                            m_stopped  = false;
        bool                                                            m_running  = false;
        std::deque<std::coroutine_handle<>>                             m_ready;
        std::vector<timer_entry>                                        m_timers;
        std::uint64_t                                                   m_next_timer_id = 1;
        std::vector<std::pair<int, std::function<void(std::uint32_t)>>> m_fd_callbacks;
        std::vector<child_entry>                                        m_children;
    };

    // `co_await sleep_for(executor, duration)`.
    struct [[nodiscard]] sleep_awaiter {
        sleep_awaiter(executor& exec, std::chrono::steady_clock::duration duration)
          : m_executor(&exec),
            m_duration(duration) {}

        [[nodiscard]] bool await_ready() const noexcept {
            return m_executor->immediate() || m_duration <= std::chrono::steady_clock::duration::zero();
        }

        void await_suspend(std::coroutine_handle<> handle) {
            m_id = m_executor->schedule_timer(std::chrono::steady_clock::now() + m_duration, [handle] {
                handle.resume();
            });
        }

        void await_resume() const noexcept {}

      private:
        executor*                           m_executor;
        std::chrono::steady_clock::duration m_duration;
        std::uint64_t                       m_id = 0;
    };

    [[nodiscard]] inline sleep_awaiter sleep_for(executor& exec, std::chrono::steady_clock::duration duration) {
        return sleep_awaiter{exec, duration};
    }

    // One-shot readiness wait. `await_resume()` returns the epoll event mask.
    struct [[nodiscard]] fd_wait_awaiter {
        fd_wait_awaiter(executor& exec, int fd, std::uint32_t events) : m_executor(&exec), m_fd(fd), m_events(events) {}

        [[nodiscard]] bool await_ready() const noexcept {
            return m_executor->immediate();
        }

        void await_suspend(std::coroutine_handle<> handle) {
            m_executor->watch_fd(m_fd, m_events, [this, handle](std::uint32_t const revents) {
                m_revents = revents;
                m_executor->unwatch_fd(m_fd);
                handle.resume();
            });
        }

        [[nodiscard]] std::uint32_t await_resume() const noexcept {
            return m_revents;
        }

      private:
        executor*     m_executor;
        int           m_fd;
        std::uint32_t m_events;
        std::uint32_t m_revents = 0;
    };

    [[nodiscard]] inline fd_wait_awaiter wait_fd(executor& exec, int fd, std::uint32_t events) {
        return fd_wait_awaiter{exec, fd, events};
    }

    // One-shot child-exit wait.
    struct [[nodiscard]] child_wait_awaiter {
        child_wait_awaiter(executor& exec, pid_t pid) : m_executor(&exec), m_pid(pid) {}

        [[nodiscard]] bool await_ready() const noexcept {
            return m_executor->immediate();
        }

        void await_suspend(std::coroutine_handle<> handle) {
            m_executor->watch_child(m_pid, [this, handle] {
                m_executor->unwatch_child(m_pid);
                handle.resume();
            });
        }

        void await_resume() const noexcept {}

      private:
        executor* m_executor;
        pid_t     m_pid;
    };

    [[nodiscard]] inline child_wait_awaiter wait_child(executor& exec, pid_t pid) {
        return child_wait_awaiter{exec, pid};
    }

    // Drive a lazy task to completion using `exec` for suspended awaitables.
    // Inline tasks complete on the first resume; event-loop tasks pump the loop
    // until the top-level frame finishes.
    template <typename T>
    T sync_wait(executor& exec, co_task<T> task) {
        task.resume();
        while (!task.done()) {
            exec.run();
        }
        return task.await_resume();
    }

} // namespace dana
