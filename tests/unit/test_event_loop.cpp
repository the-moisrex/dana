// Event-loop executor, cancellation, and async process primitives: timers, fd
// readiness, child exit, streaming reads, stdin writes, timeouts and kill.
#include "../../runtime/async_process.hpp"
#include "../../runtime/cancel.hpp"
#include "../../runtime/executor.hpp"

#include <array>
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <string_view>
#include <sys/epoll.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    template <typename T>
    T drive(dana::event_loop_executor& exec, dana::co_task<T> task) {
        task.resume();
        while (!task.done()) {
            exec.run_until_idle();
            if (!task.done()) {
                exec.run_once(5);
            }
        }
        return task.await_resume();
    }

    dana::co_task<int> timer_value(dana::event_loop_executor& exec, std::chrono::milliseconds delay) {
        co_await dana::sleep_for(exec, delay);
        co_return 42;
    }

    dana::co_task<int> read_byte(dana::event_loop_executor& exec, int fd) {
        auto const events = co_await dana::wait_fd(exec, fd, EPOLLIN);
        char       byte   = 0;
        auto const n      = ::read(fd, &byte, 1);
        co_return (events & EPOLLIN) != 0 && n == 1 ? byte : -1;
    }

    dana::co_task<std::string> run_cat(dana::event_loop_executor& exec, std::string input, int& code) {
        dana::async::process_options options;
        options.argv       = {"/bin/cat"};
        options.stdin_data = std::move(input);
        auto        proc   = co_await dana::async::spawn_process(exec, std::move(options));
        std::string out;
        while (auto chunk = co_await proc.read_stdout()) {
            out += *chunk;
        }
        code = co_await proc.wait();
        co_return out;
    }

    dana::co_task<int> run_timeout(dana::event_loop_executor& exec, bool& timed_out) {
        dana::async::process_options options;
        options.argv    = {"/bin/sh", "-c", "sleep 5"};
        options.timeout = std::chrono::milliseconds(30);
        auto       proc = co_await dana::async::spawn_process(exec, std::move(options));
        auto const code = co_await proc.wait();
        timed_out       = proc.timed_out();
        co_return code;
    }

    dana::co_task<int> run_cancel(dana::event_loop_executor& exec, dana::cancel_source const& source) {
        dana::async::process_options options;
        options.argv    = {"/bin/sh", "-c", "sleep 5"};
        options.cancel  = source.token();
        auto       proc = co_await dana::async::spawn_process(exec, std::move(options));
        auto const code = co_await proc.wait();
        co_return code;
    }

} // namespace

int main() {
    using namespace std::chrono_literals;

    {
        dana::event_loop_executor exec;
        auto const                start = std::chrono::steady_clock::now();
        auto const                value = drive(exec, timer_value(exec, 15ms));
        auto const                took  = std::chrono::steady_clock::now() - start;
        check(value == 42, "timer resumes the coroutine");
        check(took >= 10ms, "timer waits for the deadline");
    }

    {
        dana::event_loop_executor exec;
        std::array<int, 2>        pipe_fds = {-1, -1};
        check(::pipe2(pipe_fds.data(), O_CLOEXEC) == 0, "pipe created");
        int const flags = ::fcntl(pipe_fds[0], F_GETFL, 0);
        ::fcntl(pipe_fds[0], F_SETFL, flags | O_NONBLOCK);
        auto task = read_byte(exec, pipe_fds[0]);
        task.resume();
        check(!task.done(), "fd wait suspends before data arrives");
        char const byte    = 'x';
        auto const written = ::write(pipe_fds[1], &byte, 1);
        check(written == 1, "wrote one byte");
        while (!task.done()) {
            exec.run_once(5);
        }
        check(task.await_resume() == 'x', "fd readiness resumes the reader");
        ::close(pipe_fds[0]);
        ::close(pipe_fds[1]);
    }

    {
        dana::event_loop_executor exec;
        int                       code = -1;
        auto const                out  = drive(exec, run_cat(exec, "hello\nworld\n", code));
        check(out == "hello\nworld\n", "async process pipes stdin to stdout");
        check(code == 0, "async process reports exit code");
    }

    {
        dana::event_loop_executor exec;
        bool                      timed_out = false;
        auto const                code      = drive(exec, run_timeout(exec, timed_out));
        check(timed_out, "async process timeout marks the handle");
        check(code != 0, "timed out process has non-zero exit code");
    }

    {
        dana::event_loop_executor exec;
        dana::cancel_source       source;
        auto                      task = run_cancel(exec, source);
        task.resume();
        exec.run_until_idle();
        source.cancel();
        while (!task.done()) {
            exec.run_until_idle();
            if (!task.done()) {
                exec.run_once(5);
            }
        }
        check(task.await_resume() != 0, "cancellation kills the child process");
    }

    {
        dana::cancel_source source;
        int                 called = 0;
        {
            auto const                      token = source.token();
            dana::cancel_subscription const sub{token, [&called] {
                                                    ++called;
                                                }};
            source.cancel();
            check(called == 1, "cancel callback fires once");
            source.cancel();
            check(called == 1, "second cancel is a no-op");
        }
        check(source.cancelled(), "source reports cancelled");
        bool threw = false;
        try {
            source.token().throw_if_cancelled();
        } catch (dana::cancelled_error const&) {
            threw = true;
        }
        check(threw, "throw_if_cancelled throws cancelled_error");
    }

    if (failures == 0) {
        std::cout << "test_event_loop: all checks passed\n";
    }
    return failures == 0 ? 0 : 1;
}
