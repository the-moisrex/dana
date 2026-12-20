#pragma once

// Structured concurrency for coroutine middleware (D17/P3.8). Tasks are lazy
// `co_task<T>` values; `when_all`/`when_any` start them together, keep every
// child frame alive until it settles, cancel siblings on the first exception or
// completion (when a cancel token is supplied), and resume the parent exactly
// once. `scope` owns a cancel source plus a set of child tasks and joins them
// deterministically on exit. No detached tasks and no worker threads.

#include "cancel.hpp"
#include "co_task.hpp"

#include <cstddef>
#include <exception>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace dana::async {

    namespace detail {

        template <typename T>
        using stored_t = std::conditional_t<std::is_void_v<T>, std::monostate, T>;

        template <typename T>
        struct slot {
            explicit slot(co_task<T> initial) : task(std::move(initial)) {}

            co_task<T>                 task;
            std::optional<stored_t<T>> result;
            std::exception_ptr         error;
            bool                       done = false;
        };

        template <typename T>
        struct join_state {
            std::vector<std::unique_ptr<slot<T>>> slots;
            std::size_t                           remaining = 0;
            std::coroutine_handle<>               caller{};
            bool                                  suspended = false;
            bool                                  any_mode  = false;
            std::size_t                           first     = static_cast<std::size_t>(-1);
            cancel_source*                        cancel    = nullptr;
            std::exception_ptr                    first_error;
        };

        template <typename T, bool Any>
        struct join_awaiter {
            std::shared_ptr<join_state<T>> state;

            [[nodiscard]] bool await_ready() const noexcept {
                return state->slots.empty();
            }

            bool await_suspend(std::coroutine_handle<> caller) {
                auto const shared = state;
                state->caller     = caller;
                state->remaining  = state->slots.size();
                for (std::size_t i = 0; i < state->slots.size(); ++i) {
                    auto& entry = *state->slots[i];
                    entry.task.set_completion_hook([shared, i]() -> std::coroutine_handle<> {
                        auto& slot = *shared->slots[i];
                        try {
                            if constexpr (std::is_void_v<T>) {
                                slot.task.await_resume();
                            } else {
                                slot.result.emplace(slot.task.await_resume());
                            }
                        } catch (...) {
                            slot.error = std::current_exception();
                        }
                        if (slot.error) {
                            if (!shared->first_error) {
                                shared->first_error = slot.error;
                            }
                            if (shared->cancel != nullptr) {
                                shared->cancel->cancel();
                            }
                        }
                        if (shared->any_mode && shared->first == static_cast<std::size_t>(-1)) {
                            shared->first = i;
                            if (shared->cancel != nullptr) {
                                shared->cancel->cancel();
                            }
                        }
                        --shared->remaining;
                        if (shared->remaining == 0 && shared->suspended) {
                            shared->suspended = false;
                            auto const handle = shared->caller;
                            shared->caller    = {};
                            return handle ? handle : std::noop_coroutine();
                        }
                        return std::noop_coroutine();
                    });
                }
                for (std::size_t i = 0; i < state->slots.size(); ++i) {
                    auto& entry = *state->slots[i];
                    entry.task.resume();
                }
                if (state->remaining == 0) {
                    return false;
                }
                state->suspended = true;
                return true;
            }

            auto await_resume() {
                state->suspended = false;
                if constexpr (Any) {
                    if (state->first < state->slots.size() && state->slots[state->first]->error) {
                        std::rethrow_exception(state->slots[state->first]->error);
                    }
                    return state->first;
                } else {
                    if (state->first_error) {
                        std::rethrow_exception(state->first_error);
                    }
                }
                if constexpr (Any) {
                    return state->first;
                } else if constexpr (std::is_void_v<T>) {
                    return;
                } else {
                    std::vector<std::optional<T>> results;
                    results.reserve(state->slots.size());
                    for (auto& entry_ptr : state->slots) {
                        results.push_back(std::move(entry_ptr->result));
                    }
                    return results;
                }
            }
        };

    } // namespace detail

    // Run every task concurrently and return their results in input order.
    // The first exception cancels `cancel` (if supplied) and is rethrown after all siblings have settled.
    template <typename T>
    [[nodiscard]] auto when_all(std::vector<co_task<T>> tasks, cancel_source* cancel = nullptr) {
        auto state    = std::make_shared<detail::join_state<T>>();
        state->cancel = cancel;
        state->slots.reserve(tasks.size());
        for (auto& task : tasks) {
            state->slots.push_back(std::make_unique<detail::slot<T>>(std::move(task)));
        }
        return detail::join_awaiter<T, false>{std::move(state)};
    }

    /// Run every task concurrently and return the index of the first one that completes.
    /// The remaining tasks are canceled through `cancel` (if supplied) and joined before returning.
    template <typename T>
    [[nodiscard]] auto when_any(std::vector<co_task<T>> tasks, cancel_source* cancel = nullptr) {
        auto state      = std::make_shared<detail::join_state<T>>();
        state->cancel   = cancel;
        state->any_mode = true;
        state->slots.reserve(tasks.size());
        for (auto& task : tasks) {
            state->slots.push_back(std::make_unique<detail::slot<T>>(std::move(task)));
        }
        return detail::join_awaiter<T, true>{std::move(state)};
    }

    // A structured group of child tasks. `join()` waits for all of them; a
    // failure cancels siblings. The scope must outlive its joined children.
    struct [[nodiscard]] scope {
        scope()                        = default;
        scope(scope const&)            = delete;
        scope& operator=(scope const&) = delete;

        [[nodiscard]] cancel_token token() const noexcept {
            return m_cancel.token();
        }

        void cancel() {
            m_cancel.cancel();
        }

        void spawn(co_task<void> task) {
            m_tasks.push_back(std::move(task));
        }

        [[nodiscard]] co_task<void> join() {
            if (m_tasks.empty()) {
                co_return;
            }
            auto tasks = std::move(m_tasks);
            m_tasks.clear();
            (void) co_await when_all<void>(std::move(tasks), &m_cancel);
        }

      private:
        cancel_source              m_cancel;
        std::vector<co_task<void>> m_tasks;
    };

} // namespace dana::async
