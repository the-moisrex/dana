// Structured concurrency: when_all preserves input order, when_any cancels the
// losers, a failing child cancels siblings, and a scope joins every child.
#include "../../runtime/async.hpp"
#include "../../runtime/executor.hpp"

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    dana::co_task<int> delayed(dana::executor& exec, int value, std::chrono::milliseconds delay, bool& ran) {
        co_await dana::sleep_for(exec, delay);
        ran = true;
        co_return value;
    }

    dana::co_task<int> fail_after(dana::executor& exec, std::chrono::milliseconds delay) {
        co_await dana::sleep_for(exec, delay);
        throw std::runtime_error{"boom"};
    }

    dana::co_task<int> observe_cancel(dana::executor& exec, dana::cancel_token token) {
        co_await dana::sleep_for(exec, std::chrono::milliseconds(20));
        token.throw_if_cancelled();
        co_return 7;
    }

    dana::co_task<void> scoped_work(dana::executor& exec, int& counter) {
        co_await dana::sleep_for(exec, std::chrono::milliseconds(5));
        ++counter;
    }

} // namespace

int main() {
    using namespace std::chrono_literals;

    {
        dana::inline_executor           exec;
        bool                            ran_a = false;
        bool                            ran_b = false;
        std::vector<dana::co_task<int>> tasks;
        tasks.push_back(delayed(exec, 1, 5ms, ran_a));
        tasks.push_back(delayed(exec, 2, 1ms, ran_b));
        auto const run = [&] -> dana::co_task<std::vector<std::optional<int>>> {
            auto values = co_await dana::async::when_all<int>(std::move(tasks));
            co_return values;
        };
        auto results = dana::sync_wait(run());
        check(results.size() == 2 && results[0] == 1 && results[1] == 2, "when_all keeps input order");
    }

    {
        dana::event_loop_executor       exec;
        bool                            ran_a = false;
        bool                            ran_b = false;
        std::vector<dana::co_task<int>> tasks;
        tasks.push_back(delayed(exec, 10, 20ms, ran_a));
        tasks.push_back(delayed(exec, 20, 1ms, ran_b));
        auto const run = [&] -> dana::co_task<std::vector<std::optional<int>>> {
            auto values = co_await dana::async::when_all<int>(std::move(tasks));
            co_return values;
        };
        auto task = run();
        task.resume();
        while (!task.done()) {
            exec.run_until_idle();
            if (!task.done()) {
                exec.run_once(5);
            }
        }
        auto values = task.await_resume();
        check(ran_a && ran_b, "when_all runs both timer children");
        check(values.size() == 2 && values[0] == 10 && values[1] == 20, "when_all event loop order");
    }

    {
        dana::event_loop_executor       exec;
        dana::cancel_source             cancel;
        bool                            ran_loser = false;
        std::vector<dana::co_task<int>> tasks;
        tasks.push_back(observe_cancel(exec, cancel.token()));
        tasks.push_back(delayed(exec, 99, 1ms, ran_loser));
        auto const run = [&] -> dana::co_task<std::size_t> {
            co_return co_await dana::async::when_any<int>(std::move(tasks), &cancel);
        };
        auto task = run();
        task.resume();
        while (!task.done()) {
            exec.run_until_idle();
            if (!task.done()) {
                exec.run_once(5);
            }
        }
        auto const index = task.await_resume();
        check(index == 1, "when_any returns the first completed index");
        check(cancel.cancelled(), "when_any cancels the remaining children");
    }

    {
        dana::inline_executor           exec;
        dana::cancel_source             cancel;
        std::vector<dana::co_task<int>> tasks;
        tasks.push_back(fail_after(exec, 1ms));
        tasks.push_back(observe_cancel(exec, cancel.token()));
        auto const run = [&] -> dana::co_task<int> {
            auto values = co_await dana::async::when_all<int>(std::move(tasks), &cancel);
            co_return values[0].value_or(0);
        };
        auto task  = run();
        bool threw = false;
        try {
            dana::sync_wait(std::move(task));
        } catch (std::runtime_error const&) {
            threw = true;
        }
        check(threw, "when_all rethrows the first child exception");
        check(cancel.cancelled(), "when_all cancels siblings on failure");
    }

    {
        dana::inline_executor exec;
        int                   counter = 0;
        dana::async::scope    scope;
        scope.spawn(scoped_work(exec, counter));
        scope.spawn(scoped_work(exec, counter));
        dana::sync_wait(scope.join());
        check(counter == 2, "scope joins every child");
    }

    if (failures == 0) {
        std::cout << "test_async_scope: all checks passed\n";
    }
    return failures == 0 ? 0 : 1;
}
