#pragma once

// A minimal lazy coroutine task used by the agent layer. The agent's `run` is a
// coroutine, so `co_await ctx.run_tool(...)` reads like straight-line code while
// the session loop stays in control of resumption.
//
// This is deliberately small: one value, one exception, one continuation. There
// is no scheduler here; an awaitable either completes inline (v1) or suspends and
// resumes through `final_suspend`. A future async transport can keep the same
// agent code and change only the awaitables.

#include <coroutine>
#include <exception>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace dana::agents {

    // NOLINTBEGIN(misc-non-private-member-variables-in-classes, readability-convert-member-functions-to-static)
    template <typename T>
    class task;

    namespace detail {

        template <typename T>
        struct task_promise {
            std::optional<T>        value{};
            std::exception_ptr      error{};
            std::coroutine_handle<> continuation;

            task<T> get_return_object();

            std::suspend_always initial_suspend() noexcept {
                return {};
            }

            struct final_awaiter {
                [[nodiscard]] bool await_ready() const noexcept {
                    return false;
                }

                std::coroutine_handle<> await_suspend(std::coroutine_handle<task_promise> handle) noexcept {
                    auto const next = handle.promise().continuation;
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
        };

        template <>
        struct task_promise<void> {
            std::exception_ptr      error{};
            std::coroutine_handle<> continuation;

            task<void> get_return_object();

            std::suspend_always initial_suspend() noexcept {
                return {};
            }

            struct final_awaiter {
                [[nodiscard]] bool await_ready() const noexcept {
                    return false;
                }

                std::coroutine_handle<> await_suspend(std::coroutine_handle<task_promise> handle) noexcept {
                    auto const next = handle.promise().continuation;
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
        };

    } // namespace detail

    template <typename T>
    class task {
      public:
        using promise_type = detail::task_promise<T>;

        explicit task(std::coroutine_handle<promise_type> handle) : handle_(handle) {}

        task(task const&)            = delete;
        task& operator=(task const&) = delete;

        task(task&& other) noexcept : handle_(std::exchange(other.handle_, {})) {}

        task& operator=(task&& other) noexcept {
            if (this != &other) {
                if (handle_) {
                    handle_.destroy();
                }
                handle_ = std::exchange(other.handle_, {});
            }
            return *this;
        }

        ~task() {
            if (handle_) {
                handle_.destroy();
            }
        }

        [[nodiscard]] bool await_ready() const noexcept {
            return false;
        }

        std::coroutine_handle<> await_suspend(std::coroutine_handle<> caller) {
            handle_.promise().continuation = caller;
            return handle_;
        }

        T await_resume() {
            auto const& promise = handle_.promise();
            if (promise.error) {
                std::rethrow_exception(promise.error);
            }
            if constexpr (std::is_void_v<T>) {
                return;
            } else {
                return std::move(promise.value.value());
            }
        }

      private:
        std::coroutine_handle<promise_type> handle_;
    };

    template <typename T>
    task<T> detail::task_promise<T>::get_return_object() {
        return task<T>{std::coroutine_handle<task_promise>::from_promise(*this)};
    }

    inline task<void> detail::task_promise<void>::get_return_object() {
        return task<void>{std::coroutine_handle<task_promise>::from_promise(*this)};
    }

    namespace detail {

        struct sync_wait_driver {
            struct promise_type {
                sync_wait_driver get_return_object() {
                    return {};
                }

                std::suspend_never initial_suspend() noexcept {
                    return {};
                }

                std::suspend_never final_suspend() noexcept {
                    return {};
                }

                void return_void() noexcept {}

                void unhandled_exception() {
                    std::terminate();
                }
            };
        };

        template <typename T>
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-reference-coroutine-parameters)
        sync_wait_driver sync_wait_impl(task<T>& value, T& out) {
            out = co_await value;
        }

        // NOLINTNEXTLINE(cppcoreguidelines-avoid-reference-coroutine-parameters, misc-const-correctness)
        inline sync_wait_driver sync_wait_impl(task<void>& value) {
            co_await value;
        }

    } // namespace detail

    // Drive a lazy task to completion. Intended for tests and synchronous callers;
    // the session loop normally awaits the task itself.
    template <typename T>
    T sync_wait(task<T> value) {
        if constexpr (std::is_void_v<T>) {
            detail::sync_wait_impl(value);
            return;
        } else {
            T out{};
            detail::sync_wait_impl(value, out);
            return out;
        }
    }

    // NOLINTEND(misc-non-private-member-variables-in-classes, readability-convert-member-functions-to-static)

} // namespace dana::agents
