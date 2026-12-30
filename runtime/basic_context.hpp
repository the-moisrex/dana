#pragma once

#include "cancel.hpp"
#include "chain_scope.hpp"
#include "chain_state.hpp"
#include "chaining.hpp"
#include "dynamic_scope.hpp"
#include "errors.hpp"
#include "events.hpp"
#include "hook_registry.hpp"
#include "stage.hpp"

#include <coroutine>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace dana {

    struct tool_descriptor;
    class executor;

    // The dispatcher-owned, borrowed cursor into a linear invocation plan.
    // `index` is the next unexecuted invocation; `advance()` runs the requested
    // number of steps through `run_step`, which owns the step boundary. A null
    // cursor (or a past-end cursor) makes `next*()` a defined no-op.
    struct [[nodiscard]] chain_cursor {
        std::span<tool_descriptor const*> plan;
        std::size_t                       index = 0;
        std::size_t                       end   = 0;
        std::function<void(std::size_t)>  run_step;

        // Optional body sub-plan (D18): a body-taking node's invocation body is
        // its own linear plan with an explicit `.end` boundary.
        std::span<prompt_invocation const> body_plan;
        std::span<tool_descriptor const*>  body_descs;
        std::size_t                        body_index = 0;
        std::size_t                        body_end   = 0;

        [[nodiscard]] std::size_t remaining() const noexcept {
            return index < end ? end - index : 0;
        }

        [[nodiscard]] std::size_t body_remaining() const noexcept {
            return body_index < body_end ? body_end - body_index : 0;
        }

        void advance(std::size_t count) {
            while (count > 0 && index < end) {
                --count;
                std::size_t const i = index++;
                if (run_step) {
                    run_step(i);
                }
            }
        }
    };

    struct [[nodiscard]] presentation_options {
        std::optional<std::size_t> head_lines;
    };

    struct [[nodiscard]] invocation_options {
        chain_state*               chain      = nullptr;
        chain_cursor*              cursor     = nullptr;
        std::optional<std::size_t> head_lines = std::nullopt;
        cancel_token               cancel{};
        executor*                  exec  = nullptr;
        chain_scope*               scope = nullptr;
    };

    /**
     * The merged per-invocation contract: read side (old `view`), write side
     * (old `result`), typed output events, direct chain-context operations, and
     * the borrowed continuation cursor. All fields are private; tools use
     * accessors/mutators so borrowing, streaming, and cursor invariants stay
     * enforceable. The legacy `view`/`result` adapter builds temporary DTOs at
     * the boundary, but the context owns the invocation state.
     */
    struct [[nodiscard]] basic_context : thread_binding<basic_context> {
        basic_context(
          std::string_view           name,
          text::string_views         args,
          facts const&               prior,
          environment const&         env,
          stdin_source&              in,
          std::string_view           text     = {},
          std::size_t                index    = 0,
          text::string_views         body     = {},
          chain_state*               chain    = nullptr,
          std::optional<std::size_t> head     = std::nullopt,
          access                     granted  = access::all,
          bool                       api_mode = false,
          invocation_options const&  options  = {});

        // Owned-storage constructor used by in-process sub-tool invocations:
        // the returned context owns its prior facts, environment copy and stdin
        // source, so it can be moved out of the child frame safely.
        basic_context(
          std::string_view           name,
          text::string_views         args,
          facts&&                    prior,
          environment&&              env,
          stdin_source&&             in,
          std::string_view           text,
          std::size_t                index,
          text::string_views         body,
          chain_state*               chain,
          std::optional<std::size_t> head,
          access                     granted,
          bool                       api_mode,
          invocation_options const&  options = {});

        basic_context(basic_context const&)            = delete;
        basic_context& operator=(basic_context const&) = delete;
        basic_context(basic_context&& other) noexcept;
        basic_context& operator=(basic_context&& other) noexcept;
        ~basic_context() = default;

        // Read accessors (borrowed/read-only).
        [[nodiscard]] std::string_view name() const noexcept {
            return m_name;
        }

        [[nodiscard]] text::string_views args() const noexcept {
            return text::string_views(m_args);
        }

        [[nodiscard]] std::string_view text() const noexcept {
            return m_text;
        }

        [[nodiscard]] std::size_t index() const noexcept {
            return m_index;
        }

        [[nodiscard]] text::string_views body() const noexcept {
            return m_body;
        }

        [[nodiscard]] facts const& prior() const noexcept {
            return *m_prior;
        }

        [[nodiscard]] environment const& env() const noexcept {
            return *m_env;
        }

        [[nodiscard]] stdin_source& input() const noexcept {
            return *m_in;
        }

        [[nodiscard]] chain_state const* chain() const noexcept {
            return m_chain;
        }

        [[nodiscard]] std::optional<std::size_t> head() const noexcept {
            return m_head;
        }

        [[nodiscard]] access granted() const noexcept {
            return m_granted;
        }

        [[nodiscard]] bool api_mode() const noexcept {
            return m_api_mode;
        }

        [[nodiscard]] cancel_token cancellation() const noexcept {
            return m_cancel;
        }

        void set_cancel_token(cancel_token token) noexcept {
            m_cancel = std::move(token);
        }

        void check_cancelled() const {
            m_cancel.throw_if_cancelled();
        }

        [[nodiscard]] executor* exec() const noexcept {
            return m_executor;
        }

        void set_executor(executor* value) noexcept {
            m_executor = value;
        }

        [[nodiscard]] chain_scope* scope() const noexcept {
            return m_scope;
        }

        void set_scope(chain_scope* value) noexcept {
            m_scope = value;
        }

        void set_granted(access const value) noexcept {
            m_granted = value;
        }

        void set_api_mode(bool const value) noexcept {
            m_api_mode = value;
        }

        // Build a shallow read-side context over the same borrowed invocation
        // state with a narrowed capability mask and API mode. Used by an agent
        // session to derive its own view of the caller's context.
        [[nodiscard]] basic_context derive(access granted, bool api_mode) const;

        // Captured output. The non-const overloads expose the owned buffers to
        // nodes that assign or append directly; const callers see read-only views.
        [[nodiscard]] std::string& out() noexcept {
            return m_out;
        }

        [[nodiscard]] std::string_view out() const noexcept {
            return m_out;
        }

        [[nodiscard]] std::string& err() noexcept {
            return m_stderr_buffer;
        }

        [[nodiscard]] std::string_view err() const noexcept {
            return m_stderr_buffer;
        }

        [[nodiscard]] std::string& diagnostic_buffer() noexcept {
            return m_err;
        }

        [[nodiscard]] std::string_view diagnostic_buffer() const noexcept {
            return m_err;
        }

        [[nodiscard]] bool out_streamed() const noexcept {
            return m_stdout_streamed;
        }

        [[nodiscard]] bool err_streamed() const noexcept {
            return m_stderr_streamed;
        }

        [[nodiscard]] stream_config const& stream() const noexcept {
            return m_stream;
        }

        void set_stream(stream_config stream) {
            m_stream = std::move(stream);
        }

        // Result mutators.
        // Replace the captured stdout without streaming it again (a node that
        // already streamed its prose and now publishes the final answer).
        void set_output(std::string_view text) {
            m_out.assign(text);
        }

        void set_diagnostic(std::string_view text) {
            m_err.assign(text);
        }

        [[nodiscard]] facts& published() noexcept {
            return m_published;
        }

        [[nodiscard]] facts const& published() const noexcept {
            return m_published;
        }

        [[nodiscard]] bool no_clipboard() const noexcept {
            return m_no_clipboard;
        }

        void set_no_clipboard(bool const value) noexcept {
            m_no_clipboard = value;
        }

        [[nodiscard]] bool silent() const noexcept {
            return m_silent;
        }

        void set_silent(bool const value) noexcept {
            m_silent = value;
        }

        [[nodiscard]] bool folded() const noexcept {
            return m_folded;
        }

        void set_folded(bool const value) noexcept {
            m_folded = value;
        }

        [[nodiscard]] bool clear_requested() const noexcept {
            return m_clear;
        }

        void set_clear(bool const value) noexcept {
            m_clear = value;
        }

        [[nodiscard]] std::optional<chain_state> const& restore_snapshot() const noexcept {
            return m_restore;
        }

        void set_restore(chain_state snapshot, bool const append = false) {
            m_restore        = std::move(snapshot);
            m_restore_append = append;
        }

        void set_restore_append(bool const value) noexcept {
            m_restore_append = value;
        }

        [[nodiscard]] bool restore_append() const noexcept {
            return m_restore_append;
        }

        void set_stdout_streamed(bool const value) noexcept {
            m_stdout_streamed = value;
        }

        void set_stderr_streamed(bool const value) noexcept {
            m_stderr_streamed = value;
        }

        // Move the write side (captured output, flags, published facts and stream
        // wiring) from another context while keeping this context's read side.
        // Used when a node delegates its work to a child invocation.
        void adopt_output(basic_context&& other) noexcept;

        void set_head(std::optional<std::size_t> head) noexcept {
            m_head = head;
        }

        void set_chain(chain_state* chain) noexcept {
            m_chain = chain;
        }

        // Output streaming helpers; they route through the same typed pipeline as
        // `emit`, so hooks, capture and the live writer stay consistent.
        void write_stdout(std::string_view chunk);
        void write_stderr(std::string_view chunk);
        void finish_streams() const;

        // Typed output pipeline. `emit(out_event)` appends to the captured out
        // buffer and tees to the live writer; `err_event` goes to stderr.
        void emit(output_event event);
        void emit(out_event event);
        void emit(err_event event);
        void emit(std::string_view chunk);
        void emit_component(ui::emitted_component const& component);

        // Apply the registered typed output pipeline to one chunk. Shared by
        // direct writes and emitted output events.
        void apply_output_filter(output_stream stream, std::string& chunk);

        // Direct chain-context operations: immediate and non-transactional.
        // Tools must do fallible work before mutating.
        void clear();
        void replace_context(std::string_view text);
        void append_context(std::string_view text, bool redacted = false);
        void restore(chain_state const& snapshot);
        void suppress_output();

        // Continuation: run the next invocation or all remaining through the
        // dispatcher step loop. Past-end is a defined no-op.
        class next_awaiter {
          public:
            next_awaiter(chain_cursor* cursor, bool all, cancel_token cancel) noexcept
              : m_cursor(cursor),
                m_all(all),
                m_cancel(std::move(cancel)) {}

            [[nodiscard]] bool await_ready() const noexcept {
                return true;
            }

            void await_suspend(std::coroutine_handle<>) const noexcept {}

            void await_resume() const {
                m_cancel.throw_if_cancelled();
                if (m_cursor != nullptr) {
                    m_cursor->advance(m_all ? m_cursor->remaining() : 1);
                }
                m_cancel.throw_if_cancelled();
            }

          private:
            chain_cursor* m_cursor;
            bool          m_all;
            cancel_token  m_cancel;
        };

        [[nodiscard]] next_awaiter next() const noexcept {
            return {m_cursor, false, m_cancel};
        }

        [[nodiscard]] next_awaiter next_all() const noexcept {
            return {m_cursor, true, m_cancel};
        }

        // Plan/cursor introspection (flattened accessors, no wrapper structs).
        [[nodiscard]] tool_descriptor const*             previous_tool() const noexcept;
        [[nodiscard]] tool_descriptor const*             next_tool() const noexcept;
        [[nodiscard]] bool                               at_end() const noexcept;
        [[nodiscard]] bool                               at_body_end() const noexcept;
        [[nodiscard]] std::span<prompt_invocation const> body_plan() const noexcept;

        // Presentation options stripped from `args()`.
        [[nodiscard]] presentation_options const& presentation() const noexcept {
            return m_presentation;
        }

        [[nodiscard]] std::optional<std::size_t> head_lines() const noexcept {
            return m_presentation.head_lines;
        }

      private:
        basic_context(basic_context const& source, access granted, bool api_mode);

        // Read side (absorbed from `view`).
        std::string_view            m_name;
        std::string_view            m_text;
        std::size_t                 m_index = 0;
        text::string_views          m_body;
        facts const*                m_prior = nullptr;
        environment const*          m_env   = nullptr;
        stdin_source*               m_in    = nullptr;
        std::optional<facts>        m_owned_prior;
        std::optional<environment>  m_owned_env;
        std::optional<stdin_source> m_owned_in;
        std::optional<std::size_t>  m_head     = std::nullopt;
        access                      m_granted  = access::all;
        bool                        m_api_mode = false;

        // Write side (absorbed from `result`).
        std::string                m_out;
        std::string                m_err;
        std::string                m_stderr_buffer;
        facts                      m_published;
        bool                       m_no_clipboard = false;
        bool                       m_clear        = false;
        std::optional<chain_state> m_restore;
        bool                       m_restore_append  = false;
        bool                       m_silent          = false;
        bool                       m_folded          = false;
        bool                       m_stdout_streamed = false;
        bool                       m_stderr_streamed = false;
        stream_config              m_stream{};

        // Invocation wiring.
        chain_state*                      m_chain  = nullptr;
        chain_cursor*                     m_cursor = nullptr;
        cancel_token                      m_cancel;
        executor*                         m_executor = nullptr;
        chain_scope*                      m_scope    = nullptr;
        presentation_options              m_presentation;
        std::vector<std::string_view>     m_args;
        std::unique_ptr<invocation_hooks> m_hooks;

        void move_from(basic_context& other) noexcept;
    };

    // Ambient accessor: `context.args()`, `context.out()`, etc. operate on the
    // currently bound invocation context. The proxy forwards every public
    // operation so tools no longer take a `basic_context&` parameter.
    struct [[nodiscard]] context_proxy {
        [[nodiscard]] basic_context* ptr() const noexcept {
            auto* const active = basic_context::instance();
            assert(active != nullptr && "dana::context accessed without a bound basic_context");
            return active;
        }

        [[nodiscard]] std::string_view name() const noexcept {
            return ptr()->name();
        }

        [[nodiscard]] text::string_views args() const noexcept {
            return ptr()->args();
        }

        [[nodiscard]] std::string_view text() const noexcept {
            return ptr()->text();
        }

        [[nodiscard]] std::size_t index() const noexcept {
            return ptr()->index();
        }

        [[nodiscard]] text::string_views body() const noexcept {
            return ptr()->body();
        }

        [[nodiscard]] facts const& prior() const noexcept {
            return ptr()->prior();
        }

        [[nodiscard]] environment const& env() const noexcept {
            return ptr()->env();
        }

        [[nodiscard]] stdin_source& input() const noexcept {
            return ptr()->input();
        }

        [[nodiscard]] chain_state const* chain() const noexcept {
            return ptr()->chain();
        }

        [[nodiscard]] std::optional<std::size_t> head() const noexcept {
            return ptr()->head();
        }

        [[nodiscard]] access granted() const noexcept {
            return ptr()->granted();
        }

        [[nodiscard]] bool api_mode() const noexcept {
            return ptr()->api_mode();
        }

        [[nodiscard]] cancel_token cancellation() const noexcept {
            return ptr()->cancellation();
        }

        void set_cancel_token(cancel_token token) const noexcept {
            ptr()->set_cancel_token(std::move(token));
        }

        void check_cancelled() const {
            ptr()->check_cancelled();
        }

        [[nodiscard]] executor* exec() const noexcept {
            return ptr()->exec();
        }

        void set_executor(executor* value) const noexcept {
            ptr()->set_executor(value);
        }

        [[nodiscard]] chain_scope* scope() const noexcept {
            return ptr()->scope();
        }

        void set_scope(chain_scope* value) const noexcept {
            ptr()->set_scope(value);
        }

        void set_granted(access const value) const noexcept {
            ptr()->set_granted(value);
        }

        void set_api_mode(bool const value) const noexcept {
            ptr()->set_api_mode(value);
        }

        [[nodiscard]] basic_context derive(access granted, bool api_mode) const {
            return ptr()->derive(granted, api_mode);
        }

        [[nodiscard]] std::string& out() const noexcept {
            return ptr()->out();
        }

        [[nodiscard]] std::string& err() const noexcept {
            return ptr()->err();
        }

        [[nodiscard]] std::string& diagnostic_buffer() const noexcept {
            return ptr()->diagnostic_buffer();
        }

        [[nodiscard]] bool out_streamed() const noexcept {
            return ptr()->out_streamed();
        }

        [[nodiscard]] bool err_streamed() const noexcept {
            return ptr()->err_streamed();
        }

        [[nodiscard]] stream_config const& stream() const noexcept {
            return ptr()->stream();
        }

        void set_stream(stream_config stream) const {
            ptr()->set_stream(std::move(stream));
        }

        void set_output(std::string_view text) const {
            ptr()->set_output(text);
        }

        void set_diagnostic(std::string_view text) const {
            ptr()->set_diagnostic(text);
        }

        [[nodiscard]] facts& published() const noexcept {
            return ptr()->published();
        }

        [[nodiscard]] bool no_clipboard() const noexcept {
            return ptr()->no_clipboard();
        }

        void set_no_clipboard(bool const value) const noexcept {
            ptr()->set_no_clipboard(value);
        }

        [[nodiscard]] bool silent() const noexcept {
            return ptr()->silent();
        }

        void set_silent(bool const value) const noexcept {
            ptr()->set_silent(value);
        }

        [[nodiscard]] bool folded() const noexcept {
            return ptr()->folded();
        }

        void set_folded(bool const value) const noexcept {
            ptr()->set_folded(value);
        }

        [[nodiscard]] bool clear_requested() const noexcept {
            return ptr()->clear_requested();
        }

        void set_clear(bool const value) const noexcept {
            ptr()->set_clear(value);
        }

        [[nodiscard]] std::optional<chain_state> const& restore_snapshot() const noexcept {
            return ptr()->restore_snapshot();
        }

        void set_restore(chain_state snapshot, bool const append = false) const {
            ptr()->set_restore(std::move(snapshot), append);
        }

        void set_restore_append(bool const value) const noexcept {
            ptr()->set_restore_append(value);
        }

        [[nodiscard]] bool restore_append() const noexcept {
            return ptr()->restore_append();
        }

        void set_stdout_streamed(bool const value) const noexcept {
            ptr()->set_stdout_streamed(value);
        }

        void set_stderr_streamed(bool const value) const noexcept {
            ptr()->set_stderr_streamed(value);
        }

        void adopt_output(basic_context&& other) const noexcept {
            ptr()->adopt_output(std::move(other));
        }

        void set_head(std::optional<std::size_t> head) const noexcept {
            ptr()->set_head(head);
        }

        void set_chain(chain_state* chain) const noexcept {
            ptr()->set_chain(chain);
        }

        void write_stdout(std::string_view chunk) const {
            ptr()->write_stdout(chunk);
        }

        void write_stderr(std::string_view chunk) const {
            ptr()->write_stderr(chunk);
        }

        void finish_streams() const {
            ptr()->finish_streams();
        }

        void emit(output_event event) const {
            ptr()->emit(event);
        }

        void emit(out_event event) const {
            ptr()->emit(event);
        }

        void emit(err_event event) const {
            ptr()->emit(event);
        }

        void emit(std::string_view chunk) const {
            ptr()->emit(chunk);
        }

        void emit_component(ui::emitted_component const& component) const {
            ptr()->emit_component(component);
        }

        void apply_output_filter(output_stream stream, std::string& chunk) const {
            ptr()->apply_output_filter(stream, chunk);
        }

        void clear() const {
            ptr()->clear();
        }

        void replace_context(std::string_view text) const {
            ptr()->replace_context(text);
        }

        void append_context(std::string_view text, bool redacted = false) const {
            ptr()->append_context(text, redacted);
        }

        void restore(chain_state const& snapshot) const {
            ptr()->restore(snapshot);
        }

        void suppress_output() const {
            ptr()->suppress_output();
        }

        [[nodiscard]] basic_context::next_awaiter next() const noexcept {
            return ptr()->next();
        }

        [[nodiscard]] basic_context::next_awaiter next_all() const noexcept {
            return ptr()->next_all();
        }

        [[nodiscard]] tool_descriptor const* previous_tool() const noexcept {
            return ptr()->previous_tool();
        }

        [[nodiscard]] tool_descriptor const* next_tool() const noexcept {
            return ptr()->next_tool();
        }

        [[nodiscard]] bool at_end() const noexcept {
            return ptr()->at_end();
        }

        [[nodiscard]] bool at_body_end() const noexcept {
            return ptr()->at_body_end();
        }

        [[nodiscard]] std::span<prompt_invocation const> body_plan() const noexcept {
            return ptr()->body_plan();
        }

        [[nodiscard]] presentation_options const& presentation() const noexcept {
            return ptr()->presentation();
        }

        [[nodiscard]] std::optional<std::size_t> head_lines() const noexcept {
            return ptr()->head_lines();
        }
    };

    inline context_proxy const context{};

} // namespace dana
