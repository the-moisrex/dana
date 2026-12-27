#pragma once

#include "strings.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace dana::process {

    struct [[nodiscard]] command_result {
        std::string stdout_data;
        std::string stderr_data;
        int         exit_code = 0;
        bool        timed_out = false;
    };

    // How a child's stderr is handled.
    enum struct [[nodiscard]] stderr_mode : std::uint8_t {
        inherit,   // the child writes straight to our stderr — what a `$(...)`
                   // capture does (the tool's diagnostics appear as they run).
        capture,   // piped into command_result::stderr_data.
        to_stdout, // `2>&1` — merged into command_result::stdout_data.
        discard,   // `2>/dev/null` — thrown away.
    };

    // A subprocess, built fluently:
    //
    //     process::run_command({"git", "status"}, stdin_data, timeout);
    //     process::command{"bash", "-c", "echo hi"}.capture_stderr().run();
    //
    // `argv` is executed directly (execvp — no shell, no quoting games: an
    // argument containing spaces, quotes or newlines reaches the child intact).
    // Use command::shell() when the work genuinely needs /bin/bash semantics
    // (pipes, globs, $(...) substitution).
    struct [[nodiscard]] command {
        command() = default;

        explicit command(text::string_views const argv) : m_argv(argv.begin(), argv.end()) {}

        explicit command(std::vector<std::string> argv) : m_argv(std::move(argv)) {}

        command& arg(std::string_view str);
        command& args(text::string_views as);
        command& stdin_data(std::string data);
        command& env(text::string_views extra); // "KEY=VALUE" entries
        command& timeout(std::chrono::milliseconds timeout);
        command& stderr(stderr_mode mode);
        command& capture_stderr();              // stderr_mode::capture
        command& stderr_to_stdout();            // stderr_mode::to_stdout
        command& inherit_stderr();              // stderr_mode::inherit (default)
        command& discard_stderr();              // stderr_mode::discard (`2>/dev/null`)

        // Redirect the child's stdout to /dev/null and do not capture it. Needed
        // for tools that daemonize and inherit their descriptors (clipboard
        // owners such as wl-copy/xclip), where a captured pipe would stay open
        // and make the parent wait for the daemon.
        command& discard_stdout();

        // Tee callbacks: the matching stream is piped, each chunk is passed to the
        // callback as it arrives, and the complete text is still accumulated in
        // command_result. Used by sinks to stream to the terminal without losing
        // the answer they need for the next sink.
        using chunk_callback = std::function<void(std::string_view)>;
        command& on_stdout(chunk_callback callback);
        command& on_stderr(chunk_callback callback);

        command_result run();

      private:
        std::vector<std::string>  m_argv;
        std::string               m_stdin_data;
        std::vector<std::string>  m_env;
        std::chrono::milliseconds m_timeout{0};
        stderr_mode               m_stderr_mode{stderr_mode::inherit};
        bool                      m_discard_stdout{false};
        chunk_callback            m_stdout_callback;
        chunk_callback            m_stderr_callback;
    };

    // Incremental pull-based process stream for coroutine tools that want to
    // `co_yield` chunks as they arrive. Calls still block between yields; this is
    // the P2.10 bridge until the async event-loop executor (P3.5/P3.6).
    class [[nodiscard]] process_stream {
      public:
        explicit process_stream(
          std::vector<std::string>  argv,
          std::string               stdin_data    = {},
          std::chrono::milliseconds timeout       = {},
          stderr_mode               stderr        = stderr_mode::inherit,
          std::function<bool()>     should_cancel = {});
        process_stream(process_stream const&)            = delete;
        process_stream& operator=(process_stream const&) = delete;
        process_stream(process_stream&&)                 = delete;
        process_stream& operator=(process_stream&&)      = delete;
        ~process_stream();

        // Blocks until the next stdout chunk, EOF, or timeout. Returns nullopt on
        // EOF/timeout/failure.
        [[nodiscard]] std::optional<std::string> read_stdout();

        // Reaps the child. Safe to call after read_stdout() returns nullopt.
        command_result wait();

        void kill(int sig = 9);

        [[nodiscard]] bool cancelled() const noexcept {
            return m_cancelled;
        }

      private:
        pid_t                                 m_pid    = -1;
        int                                   m_out_fd = -1;
        std::chrono::milliseconds             m_timeout{};
        std::chrono::steady_clock::time_point m_deadline;
        bool                                  m_timed_out = false;
        bool                                  m_cancelled = false;
        bool                                  m_waited    = false;
        std::function<bool()>                 m_should_cancel;
        std::thread                           m_writer;
    };

    // Runs a bash script snippet (`/bin/bash -c <script>`), with "extras..." passed
    // as $0 $1 .... This is the escape hatch: prefer argv construction above unless
    // the command needs a real shell.
    command_result run_script(
      std::string_view          script,
      text::string_views        extras     = {},
      std::string_view          stdin_data = {},
      std::chrono::milliseconds timeout    = std::chrono::seconds(30));

    // command_result run_command(
    //   std::span<char const* const> argv,
    //   std::string_view             stdin_data = {},
    //   std::span<char const* const> env        = {},
    //   std::chrono::milliseconds    timeout    = std::chrono::seconds(30));

    command_result run_command(
      text::string_views        argv,
      std::string_view          stdin_data = {},
      text::string_views        env        = {},
      std::chrono::milliseconds timeout    = std::chrono::seconds(30));

    // True when stdin is an interactive terminal. The dispatcher already treats
    // a non-terminal stdin as piped input; interactive pickers (fzf) use the
    // same signal so they never run under the ACP agent/TUI, whose stdin is a
    // pipe or a staged context file.
    [[nodiscard]] bool stdin_is_terminal();

    // True when an interactive picker may run: stdin is a terminal, or the
    // caller explicitly forced it with PROMPT_FORCE_PICKER (used by tests and
    // by wrappers that open their own pty).
    [[nodiscard]] bool picker_available();

    struct [[nodiscard]] snippet_result {
        // stdout and stderr merged, exactly like `$(... 2>&1)`.
        std::string output;
        int         exit_code = 0;
    };

    // `$(...)` capture semantics: every trailing newline is dropped and the script
    // re-adds exactly one when it prints the value.
    std::string captured(std::string_view text);

    snippet_result run_snippet(std::string_view script, std::string_view stdin_data);


    // See if this tool exists or not
    bool tool_exists(std::string_view name) noexcept;

    // xargs: every whitespace-separated token becomes one subtitle argument (an
    // empty token list still runs the command once, like GNU xargs without -r).
    std::vector<std::string_view> xargs_tokens(std::string_view text);
} // namespace dana::process
