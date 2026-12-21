#pragma once

// Dynamic scoping (locally bound globals) for the active per-invocation
// context. A binding stores a single active pointer per thread; `dynamic_scope`
// swaps it in and restores the previous value on destruction.
//
// Coroutine rule: a `dynamic_scope` local must not live across a real
// suspension. Bind around each synchronous resume boundary instead.

#include <cassert>
#include <memory>
#include <utility>

namespace dana {

    template <typename T, auto ID = 0>
    struct [[nodiscard]] thread_binding {
        using type          = T;
        using pointer       = T*;
        using const_pointer = T const*;
        using binding       = thread_binding;

        static pointer exchange(pointer inp_ptr) noexcept {
            pointer const old_ptr = instance();
            instance()            = inp_ptr;
            return old_ptr;
        }

        [[nodiscard]] static pointer& instance() noexcept {
            thread_local pointer inst = nullptr;
            return inst;
        }
    };

    template <typename T>
    struct [[nodiscard]] dynamic_scope {
        using binding = typename T::binding;
        using pointer = typename binding::pointer;

        explicit dynamic_scope(pointer inp_ptr) noexcept : prev{binding::exchange(inp_ptr)} {}

        explicit dynamic_scope(T& ref) noexcept : dynamic_scope{std::addressof(ref)} {}

        dynamic_scope(dynamic_scope const&)                = delete;
        dynamic_scope(dynamic_scope&&) noexcept            = delete;
        dynamic_scope& operator=(dynamic_scope const&)     = delete;
        dynamic_scope& operator=(dynamic_scope&&) noexcept = delete;

        ~dynamic_scope() noexcept {
            binding::exchange(prev);
        }

      private:
        pointer prev = nullptr;
    };

} // namespace dana
