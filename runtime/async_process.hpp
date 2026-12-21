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
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <vector>

namespace dana::async {

    struct [[nodiscard]] process_options {
        std::vector<std::string>  argv;
        std::vector<std::string>  env;
        std::string               stdin_data;
        std::chrono::milliseconds timeout{0};
        cancel_token              cancel{};
        // Merge stderr into stdout when true (not used by default).
        bool merge_stderr = false;
    };

    struct process_state;

    class [[nodiscard]] process_handle {
      public:
        process_handle();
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

        [[nodiscard]] pid_t pid() const noexcept;
        [[nodiscard]] bool  running() const noexcept;
        [[nodiscard]] int   exit_code() const noexcept;
        [[nodiscard]] bool  timed_out() const noexcept;
        [[nodiscard]] bool  cancelled() const noexcept;

      private:
        friend co_task<process_handle> spawn_process(executor& exec, process_options options);

        std::shared_ptr<process_state> m_state;
    };

    [[nodiscard]] co_task<process_handle> spawn_process(executor& exec, process_options options);

} // namespace dana::async
