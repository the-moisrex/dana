#pragma once

// Async process primitives for the single-threaded event loop (D17/P3.6).
// Pipes are non-blocking and registered with the executor; `read_stdout()`,
// `read_stderr()`, `write_stdin()`, and `wait()` are coroutine awaitables.
// `inline_executor` falls back to blocking reads/waits so existing synchronous
// callers keep working.

#include "../core/process.hpp"
#include "cancel.hpp"
#include "co_task.hpp"
#include "executor.hpp"

#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>

namespace dana::async {

    struct [[nodiscard]] process_options {
        std::vector<std::string>             argv;
        std::vector<std::string>             env;
        std::string                          stdin_data;
        std::chrono::milliseconds            timeout{0};
        cancel_token                         cancel{};
        // Merge stderr into stdout when true (not used by default).
        bool                                 merge_stderr = false;
    };

    class [[nodiscard]] process_handle {
      public:
        process_handle() = default;
        process_handle(process_handle const&)            = delete;
        process_handle& operator=(process_handle const&) = delete;
        process_handle(process_handle&& other) noexcept;
        process_handle& operator=(process_handle&& other) noexcept;
        ~process_handle();

        [[nodiscard]] co_task<std::optional<std::string>> read_stdout();
        [[nodiscard]] co_task<std::optional<std::string>> read_stderr();
        [[nodiscard]] co_task<void>                       write_stdin(std::string data);
        [[nodiscard]] co_task<int>                        wait();

        void kill(int sig = 9);
        void close_stdin();

        [[nodiscard]] pid_t pid() const noexcept {
            return m_pid;
        }

        [[nodiscard]] bool running() const noexcept {
            return m_pid > 0 && !m_waited;
        }

        [[nodiscard]] int exit_code() const noexcept {
            return m_exit_code;
        }

        [[nodiscard]] bool timed_out() const noexcept {
            return m_timed_out;
        }

      private:
        friend co_task<process_handle> spawn_process(executor& exec, process_options options);

        [[nodiscard]] co_task<std::optional<std::string>> read_fd(int& fd);
        void finish_wait(int status);
        void release();

        executor*                     m_executor = nullptr;
        pid_t                         m_pid      = -1;
        int                           m_stdin_fd = -1;
        int                           m_out_fd   = -1;
        int                           m_err_fd   = -1;
        int                           m_exit_code = 0;
        bool                          m_waited    = false;
        bool                          m_timed_out = false;
        std::chrono::milliseconds     m_timeout{0};
        std::uint64_t                 m_timeout_timer = 0;
        cancel_subscription           m_cancel_sub;
    };

    [[nodiscard]] co_task<process_handle> spawn_process(executor& exec, process_options options);

} // namespace dana::async
