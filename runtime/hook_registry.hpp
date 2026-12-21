#pragma once

// Registration-time hook registry for cross-cutting behavior. Hooks run in
// deterministic registration order (no numeric priorities). Per-invocation
// filter state is created by a factory for each invocation, so no global mutable
// filter state exists.
//
// Hook families:
//   on_tool   - pre/post around every in-process invocation; never advances the
//               chain cursor.
//   on_input  - transforms materialized input once per invocation.
//   on_output - typed output event filters (out/err) applied before the captured
//               bucket and live writer see the chunk.
//   on_exit   - runs once per chain on success, error or abort.

#include "events.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace dana {

    struct basic_context;
    struct environment;
    struct chain_state;
    struct facts;

    enum struct [[nodiscard]] output_stream : std::uint8_t {
        out,
        err,
    };

    using output_filter         = std::function<void(basic_context&, output_stream, std::string&)>;
    using output_filter_factory = std::function<output_filter(basic_context&)>;
    using input_filter          = std::function<void(basic_context&, std::string&)>;
    using input_filter_factory  = std::function<input_filter(basic_context&)>;

    struct [[nodiscard]] tool_hook {
        void (*pre)(basic_context&)  = nullptr;
        void (*post)(basic_context&) = nullptr;
    };

    struct [[nodiscard]] exit_info {
        environment const* env   = nullptr;
        chain_state const* state = nullptr;
        facts const*       known = nullptr;
        std::string_view   text;
        bool               incomplete = false;
        int                exit_code  = 0;
    };

    using exit_hook_fn = std::function<void(exit_info const&)>;

    void register_tool_hook(tool_hook hook);
    void register_input_filter(input_filter_factory factory);
    void register_output_filter(output_filter_factory factory);
    void register_exit_hook(exit_hook_fn hook);

    // Per-invocation pipeline: factories are called once when the invocation's
    // context is constructed, so stateful filters keep their state only for that
    // invocation.
    struct [[nodiscard]] invocation_hooks {
        explicit invocation_hooks(basic_context& ctx);
        invocation_hooks(invocation_hooks const&)            = delete;
        invocation_hooks& operator=(invocation_hooks const&) = delete;

        void apply_input(std::string& text);
        void apply_output(output_stream stream, std::string& chunk);

        void rebind(basic_context& ctx) noexcept {
            m_context = &ctx;
        }

      private:
        basic_context*             m_context = nullptr;
        std::vector<input_filter>  m_input;
        std::vector<output_filter> m_output;
    };

    void run_tool_pre(basic_context& ctx);
    void run_tool_post(basic_context& ctx);
    void run_exit_hooks(exit_info const& info);

} // namespace dana
