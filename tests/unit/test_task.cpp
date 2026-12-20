// The runtime coroutine primitive: lazy start, move-only ownership, exception
// propagation, nested `co_await`, typed yields on `node_task`, and `sync_wait`.

#include "../../agents/task.hpp"
#include "../../runtime/co_task.hpp"

#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace {

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    dana::co_task<int> answer_task(int value) {
        co_return value + 1;
    }

    dana::co_task<int> lazy_probe(bool& started) {
        started = true;
        co_return 7;
    }

    dana::co_task<int> throwing_task() {
        throw std::runtime_error{"boom"};
        co_return 0;
    }

    dana::co_task<int> nested_task() {
        auto const inner = co_await answer_task(20);
        co_return inner + 22;
    }

    dana::node_task yielding_task() {
        co_yield "first";
        co_yield dana::err("second");
        co_return;
    }

    dana::agents::task<int> compat_task(int value) {
        co_return value * 2;
    }

    static_assert(!std::is_copy_constructible_v<dana::co_task<int>>, "co_task is move-only");
    static_assert(!std::is_copy_assignable_v<dana::co_task<int>>, "co_task is move-only");
    static_assert(std::is_move_constructible_v<dana::co_task<int>>, "co_task is movable");
    static_assert(std::same_as<dana::node_task, dana::co_task<void>>, "node_task aliases co_task<void>");

} // namespace

int main() {
    bool started = false;
    auto task    = lazy_probe(started);
    check(!started, "co_task does not start until resumed");
    check(dana::sync_wait(std::move(task)) == 7, "co_task returns its value");
    check(started, "co_task ran when driven");

    check(dana::sync_wait(answer_task(41)) == 42, "co_task<int> value");
    check(dana::sync_wait(nested_task()) == 43, "co_task nested co_await");

    bool threw = false;
    try {
        (void) dana::sync_wait(throwing_task());
    } catch (std::runtime_error const& error) {
        threw = std::string_view{error.what()} == "boom";
    }
    check(threw, "co_task rethrows captured exceptions");

    {
        auto node = yielding_task();
        check(!node.done(), "node_task starts suspended");
        node.resume();
        auto first = node.take_yielded();
        check(first && std::holds_alternative<dana::out_event>(*first), "first yield is out_event");
        if (first && std::holds_alternative<dana::out_event>(*first)) {
            check(std::get<dana::out_event>(*first).text == "first", "first yield text");
        }
        node.resume();
        auto second = node.take_yielded();
        check(second && std::holds_alternative<dana::err_event>(*second), "second yield is err_event");
        if (second && std::holds_alternative<dana::err_event>(*second)) {
            check(std::get<dana::err_event>(*second).text == "second", "second yield text");
        }
        node.resume();
        check(node.done(), "node_task completes after final resume");
        check(!node.take_yielded(), "no event after completion");
    }

    check(dana::agents::sync_wait(compat_task(21)) == 42, "agents::task compatibility alias");

    if (failures != 0) {
        std::cerr << failures << " task test(s) failed\n";
        return 1;
    }
    std::cout << "task tests passed\n";
    return 0;
}
