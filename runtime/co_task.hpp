#pragma once

// The runtime's minimal lazy coroutine task. It carries one value (or nothing for
// `void`), one exception, and one continuation. There is no scheduler here: an
// awaitable either completes inline or suspends and resumes through
// `final_suspend`. A future async executor can keep the same tool/agent code and
// change only the awaitables.
//
// Ownership: `co_task<T>` owns the coroutine frame and is move-only. Coroutine
// parameters are not stored by reference unless the caller guarantees lifetime.
// Exceptions are captured in `unhandled_exception` and rethrown by
// `await_resume` (or by the node driver after the frame finishes).
//
// `co_task<void>` doubles as the middleware node type (`node_task`) and supports
// typed `co_yield` events. A yielded `string_view` must remain valid until the
// coroutine resumes; named locals in the coroutine frame are safe. An rvalue
// `std::string` is moved into the promise frame and stays valid until the next
// yield, so `co_yield std::format(...)` is safe too.

#include "events.hpp"
#include "ui/component.hpp"

#include <coroutine>
#include <exception>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace dana {

    template <typename T>
    class [[nodiscard]] co_task;

    using node_task = co_task<void>;

    namespace detail {

        template <typename T>
        struct co_task_promise {
            co_task<T> get_return_object();

            std::suspend_always initial_suspend() noexcept {
                return {};
            }

            struct final_awaiter {
                [[nodiscard]] bool await_ready() const noexcept {
                    return false;
                }

                std::coroutine_handle<> await_suspend(std::coroutine_handle<co_task_promise> handle) noexcept {
                    auto& promise = handle.promise();
                    if (promise.completion_hook) {
                        auto const hook         = std::move(promise.completion_hook);
                        promise.completion_hook = {};
                        return hook();
                    }
                    auto const next = promise.continuation;
                    return next ? next : std::noop_coroutine();
                }

                void await_resume() const noexcept {}
            };

            final_awaiter final_suspend() noexcept {
                return {};
            }

            void return_value(T result) {
                value.emplace(std::move(result));
            }

            void unhandled_exception() {
                error = std::current_exception();
            }

          private:
            std::optional<T>                         value{};
            std::exception_ptr                       error{};
            std::coroutine_handle<>                  continuation;
            std::function<std::coroutine_handle<>()> completion_hook;

            friend class co_task<T>;
        };

        template <>
        struct co_task_promise<void> {
            co_task<void> get_return_object();

            std::suspend_always initial_suspend() noexcept {
                return {};
            }

            struct final_awaiter {
                [[nodiscard]] bool await_ready() const noexcept {
                    return false;
                }

                std::coroutine_handle<> await_suspend(std::coroutine_handle<co_task_promise> handle) noexcept {
                    auto& promise = handle.promise();
                    if (promise.completion_hook) {
                        auto const hook         = std::move(promise.completion_hook);
                        promise.completion_hook = {};
                        return hook();
                    }
                    auto const next = promise.continuation;
                    return next ? next : std::noop_coroutine();
                }

                void await_resume() const noexcept {}
            };

            final_awaiter final_suspend() noexcept {
                return {};
            }

            void return_void() noexcept {}

            void unhandled_exception() {
                error = std::current_exception();
            }

            std::suspend_always yield_value(std::string_view const text) {
                yielded.emplace(out_event{text});
                return {};
            }

            std::suspend_always yield_value(char const* const text) {
                yielded.emplace(out_event{text});
                return {};
            }

            std::suspend_always yield_value(std::string&& text) {
                owned = std::move(text);
                yielded.emplace(out_event{*owned});
                return {};
            }

            std::suspend_always yield_value(out_event const event) {
                yielded.emplace(event);
                return {};
            }

            std::suspend_always yield_value(err_event const event) {
                yielded.emplace(event);
                return {};
            }

            std::suspend_always yield_value(output_event event) {
                yielded.emplace(event);
                return {};
            }

            template <class C>
                requires(
                  std::is_aggregate_v<std::remove_cvref_t<C>> && !std::is_same_v<std::remove_cvref_t<C>, out_event> &&
                  !std::is_same_v<std::remove_cvref_t<C>, err_event>)
            std::suspend_always yield_value(C const& value) {
                emitted = ui::make_emitted(value);
                return {};
            }

            std::optional<output_event> take_yielded() {
                auto event = yielded;
                yielded.reset();
                return event;
            }

            std::optional<ui::emitted_component> take_yielded_component() {
                auto value = emitted;
                emitted.reset();
                return value;
            }

          private:
            std::exception_ptr                       error{};
            std::optional<std::string>               owned;
            std::optional<output_event>              yielded;
            std::optional<ui::emitted_component>     emitted;
            std::coroutine_handle<>                  continuation;
            std::function<std::coroutine_handle<>()> completion_hook;

            friend class co_task<void>;
        };

    } // namespace detail

    template <typename T>
    class [[nodiscard]] co_task {
      public:
        using promise_type = detail::co_task_promise<T>;

        explicit co_task(std::coroutine_handle<promise_type> frame) : handle(frame) {}

        co_task(co_task const&)            = delete;
        co_task& operator=(co_task const&) = delete;

        co_task(co_task&& other) noexcept : handle(std::exchange(other.handle, {})) {}

        co_task& operator=(co_task&& other) noexcept {
            if (this != &other) {
                if (handle) {
                    handle.destroy();
                }
                handle = std::exchange(other.handle, {});
            }
            return *this;
        }

        ~co_task() {
            if (handle) {
                handle.destroy();
            }
        }

        [[nodiscard]] bool await_ready() const noexcept {
            return false;
        }

        std::coroutine_handle<> await_suspend(std::coroutine_handle<> caller) {
            handle.promise().continuation = caller;
            return handle;
        }

        T await_resume() {
            auto& promise = handle.promise();
            if (promise.error) {
                std::rethrow_exception(promise.error);
            }
            if constexpr (std::is_void_v<T>) {
                return;
            } else {
                return std::move(promise.value.value());
            }
        }

        [[nodiscard]] bool done() const noexcept {
            return !handle || handle.done();
        }

        void resume() {
            if (handle && !handle.done()) {
                handle.resume();
            }
        }

        [[nodiscard]] std::optional<output_event> take_yielded() {
            if constexpr (std::is_void_v<T>) {
                return handle.promise().take_yielded();
            } else {
                return std::nullopt;
            }
        }

        [[nodiscard]] std::optional<ui::emitted_component> take_yielded_component() {
            if constexpr (std::is_void_v<T>) {
                return handle.promise().take_yielded_component();
            } else {
                return std::nullopt;
            }
        }

        // Install a one-shot completion hook called from `final_suspend`; it
        // returns the coroutine handle to transfer to (usually the joiner).
        void set_completion_hook(std::function<std::coroutine_handle<>()> hook) {
            if (handle) {
                handle.promise().completion_hook = std::move(hook);
            }
        }

      private:
        std::coroutine_handle<promise_type> handle;
    };

    template <typename T>
    co_task<T> detail::co_task_promise<T>::get_return_object() {
        return co_task<T>{std::coroutine_handle<co_task_promise>::from_promise(*this)};
    }

    inline co_task<void> detail::co_task_promise<void>::get_return_object() {
        return co_task<void>{std::coroutine_handle<co_task_promise>::from_promise(*this)};
    }

    // Drive a lazy task to completion. Intended for tests and synchronous callers;
    // the middleware driver resumes nodes directly so it can dispatch yields.
    // Awaitables that complete inline resume the caller through `final_suspend`,
    // so resuming the top-level frame until done runs the whole tree.
    template <typename T>
    T sync_wait(co_task<T> value) {
        while (!value.done()) {
            value.resume();
        }
        return value.await_resume();
    }

} // namespace dana
