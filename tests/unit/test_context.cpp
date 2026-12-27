// The merged context contract: middleware node invocation, typed output events,
// universal `--head` presentation filtering, cursor continuation, direct chain
// operations, and the migrated note/clear nodes.

#include "../../runtime/basic_context.hpp"
#include "../../runtime/invoke.hpp"
#include "../../runtime/tool_registry.hpp"

#include <array>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

    using dana::context;

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    void check_equal(std::string_view actual, std::string_view expected, std::string_view what) {
        if (actual != expected) {
            std::cerr << "FAIL: " << what << "\n  expected: " << expected << "\n  actual:   " << actual << '\n';
            ++failures;
        }
    }

    struct fixture {
        std::string        name = "probe";
        std::string        text = "prior context\n";
        std::string        body;
        dana::facts        prior;
        dana::environment  env;
        dana::stdin_source input;
        dana::chain_state  chain{.text = "prior context\n", .known = {}, .redacted = false, .incomplete = false};

        dana::basic_context make_context(
          std::vector<std::string_view> const& args,
          std::size_t                          index   = 0,
          dana::invocation_options const&      options = {}) {
            return {name,
                    dana::text::string_views(args),
                    prior,
                    env,
                    input,
                    text,
                    index,
                    dana::text::string_views{},
                    &chain,
                    std::nullopt,
                    dana::access::all,
                    false,
                    options};
        }
    };

    dana::node_task echo_node() {
        context.emit("out:");
        context.emit(std::string_view{context.name()});
        co_yield dana::err("err:");
        co_yield dana::err(std::string_view{context.args().empty() ? "" : context.args()[0]});
        co_await context.next();
    }

    dana::node_task head_node() {
        // Emit across chunks to verify the head limiter is streaming-safe.
        context.emit("a\nb\n");
        co_yield "c\nd\n";
        co_await context.next();
    }

    dana::node_task args_node() {
        std::string joined;
        for (auto const arg : context.args()) {
            if (!joined.empty()) {
                joined += '|';
            }
            joined.append(arg);
        }
        context.emit(joined);
        co_await context.next();
    }

    dana::node_task cursor_node() {
        context.emit(context.at_end() ? "end" : "not-end");
        co_await context.next();
        context.emit(context.at_end() ? "|end" : "|not-end");
        co_await context.next_all();
        context.emit(context.at_end() ? "|all-end" : "|all-not-end");
        co_await context.next(); // past-end is a no-op
        context.emit("|done");
    }

    dana::node_task chain_node() {
        context.append_context("added", false);
        context.replace_context("replaced\n\n");
        context.clear();
        context.append_context("after-clear", true);
        co_await context.next();
    }

    dana::node_task introspect_node() {
        auto const* prev = context.previous_tool();
        auto const* next = context.next_tool();
        std::string out;
        out += prev != nullptr ? prev->name : "none";
        out += '|';
        out += next != nullptr ? next->name : "none";
        out += context.at_end() ? "|end" : "|not-end";
        out += context.at_body_end() ? "|body-end" : "|body-not-end";
        context.emit(out);
        co_await context.next();
    }

    dana::node_task middleware_echo() {
        context.emit("out:");
        context.emit(std::string_view{context.name()});
        co_yield dana::err("err:");
        co_yield dana::err(std::string_view{context.args().empty() ? "" : context.args()[0]});
        co_return;
    }

    void test_emit_and_accessors() {
        fixture                             f;
        std::vector<std::string_view> const args = {"alpha", "beta"};
        auto                                ctx  = f.make_context(args);
        dana::stream_config                 stream;
        stream.stream_stdout = true;
        stream.stream_stderr = true;
        std::string streamed_out;
        std::string streamed_err;
        stream.stdout_writer = [&](std::string_view chunk) {
            streamed_out.append(chunk);
        };
        stream.stderr_writer = [&](std::string_view chunk) {
            streamed_err.append(chunk);
        };
        ctx.set_stream(std::move(stream));

        dana::tool_descriptor const desc{.name = "probe", .step_fn = &echo_node};
        dana::invoke_tool(desc, ctx);

        check_equal(ctx.out(), "out:probe", "emit routes stdout");
        check_equal(ctx.err(), "err:alpha", "yielded err routes stderr");
        check_equal(streamed_out, "out:probe", "emit tees stdout when streaming");
        check_equal(streamed_err, "err:alpha", "emit tees stderr when streaming");
        check(ctx.out_streamed() && ctx.err_streamed(), "streaming flags set");
    }

    void test_head_presentation() {
        fixture                             f;
        std::vector<std::string_view> const args = {"--head", "2", "keep", "--", "--head", "9"};
        auto                                ctx  = f.make_context(args);
        dana::tool_descriptor const         desc{.name = "head", .step_fn = &head_node};
        dana::invoke_tool(desc, ctx);
        check_equal(ctx.out(), "a\nb\n", "--head keeps the first N output lines");

        fixture                             zero;
        std::vector<std::string_view> const zero_args = {"--head=0"};
        auto                                zero_ctx  = zero.make_context(zero_args);
        dana::invoke_tool(desc, zero_ctx);
        check_equal(zero_ctx.out(), "", "--head=0 drops all output");

        fixture                             large;
        std::vector<std::string_view> const large_args = {"--head", "10"};
        auto                                large_ctx  = large.make_context(large_args);
        dana::invoke_tool(desc, large_ctx);
        check_equal(large_ctx.out(), "a\nb\nc\nd\n", "--head larger than output keeps everything");

        fixture                             args_f;
        std::vector<std::string_view> const raw      = {"one", "--head", "2", "two", "--", "--head", "3"};
        auto                                args_ctx = args_f.make_context(raw);
        dana::tool_descriptor const         args_desc{.name = "args", .step_fn = &args_node};
        dana::invoke_tool(args_desc, args_ctx);
        check_equal(args_ctx.out(), "one|two|--|--head|3", "--head stripped from args, -- stops parsing");

        bool missing_threw = false;
        try {
            fixture                             bad;
            std::vector<std::string_view> const missing = {"--head"};
            auto                                bad_ctx = bad.make_context(missing);
            dana::invoke_tool(args_desc, bad_ctx);
        } catch (dana::usage_error const&) {
            missing_threw = true;
        }
        check(missing_threw, "missing --head value rejected");

        bool invalid_threw = false;
        try {
            fixture                             bad;
            std::vector<std::string_view> const invalid = {"--head=abc"};
            auto                                bad_ctx = bad.make_context(invalid);
            dana::invoke_tool(args_desc, bad_ctx);
        } catch (dana::usage_error const&) {
            invalid_threw = true;
        }
        check(invalid_threw, "invalid --head value rejected");
    }

    void test_cursor() {
        fixture                             f;
        std::vector<std::string_view> const args;
        std::vector<std::size_t>            steps;
        dana::chain_cursor                  cursor;
        cursor.index    = 0;
        cursor.end      = 3;
        cursor.run_step = [&](std::size_t i) {
            steps.push_back(i);
        };
        auto ctx = f.make_context(args, 0, dana::invocation_options{.chain = &f.chain, .cursor = &cursor});
        dana::tool_descriptor const desc{.name = "cursor", .step_fn = &cursor_node};
        dana::invoke_tool(desc, ctx);
        check_equal(ctx.out(), "not-end|not-end|all-end|done", "cursor advances monotonically");
        check(steps.size() == 3 && steps[0] == 0 && steps[1] == 1 && steps[2] == 2,
              "next() runs one step, next_all() runs the rest, past-end is a no-op");
        check(cursor.index == 3, "cursor ends at end");
    }

    void test_chain_operations() {
        fixture f;
        f.chain.text       = "old";
        f.chain.redacted   = true;
        f.chain.incomplete = true;
        std::vector<std::string_view> const args;
        auto                                ctx = f.make_context(args, 0, dana::invocation_options{.chain = &f.chain});
        dana::tool_descriptor const         desc{.name = "chain", .step_fn = &chain_node};
        dana::invoke_tool(desc, ctx);
        check_equal(f.chain.text, "after-clear\n", "append/replace/clear mutate chain directly");
        check(f.chain.redacted, "append_context records redaction");
        check(!f.chain.incomplete, "replace_context clears taint");
        check(ctx.clear_requested(), "clear sets legacy dispatcher marker");

        dana::chain_state const snapshot{.text = "snap\n", .known = {}, .redacted = false, .incomplete = false};
        dana::basic_context     ctx2(
          f.name,
          dana::text::string_views(args),
          f.prior,
          f.env,
          f.input,
          f.text,
          0,
          dana::text::string_views{},
          &f.chain);
        ctx2.restore(snapshot);
        check_equal(f.chain.text, "snap\n", "restore replaces chain state");
        ctx2.set_no_clipboard(true);
        ctx2.set_silent(true);
        ctx2.set_folded(true);
        check(ctx2.no_clipboard() && ctx2.silent() && ctx2.folded(), "result mutators reach context output");
    }

    void test_adapter_parity() {
        fixture                             f;
        std::vector<std::string_view> const args = {"alpha"};
        auto                                ctx  = f.make_context(args);
        dana::tool_descriptor const         desc{.name = "probe", .step_fn = &middleware_echo};
        dana::invoke_tool(desc, ctx);

        check_equal(ctx.out(), "out:probe", "middleware stdout");
        check_equal(ctx.err(), "err:alpha", "middleware stderr");
    }

    void test_note_and_clear() {
        auto const* note_desc = dana::find_tool("note");
        check(note_desc != nullptr, "note is a middleware node");
        if (note_desc != nullptr) {
            fixture                             f;
            std::vector<std::string_view> const args = {"hello"};
            auto                                ctx  = f.make_context(args);
            dana::invoke_tool(*note_desc, ctx);
            check_equal(ctx.out(), "\nhello\n\n", "note emits note text");

            fixture head_f;
            head_f.input.load("piped\n");
            std::vector<std::string_view> const head_args = {"--head", "1"};
            auto                                head_ctx  = head_f.make_context(head_args);
            dana::invoke_tool(*note_desc, head_ctx);
            check_equal(head_ctx.out(), "piped\n", "note --head filters output only");

            fixture prepend_f;
            prepend_f.input.load("piped\n");
            std::vector<std::string_view> const prepend_args = {"--prepend", "before"};
            auto                                prepend_ctx  = prepend_f.make_context(prepend_args);
            dana::invoke_tool(*note_desc, prepend_ctx);
            check_equal(prepend_ctx.out(), "before\n\npiped\n\n", "note --prepend orders note before stdin");
        }

        auto const* clear_desc = dana::find_tool("clear");
        check(clear_desc != nullptr, "clear is a middleware node");
        if (clear_desc != nullptr) {
            fixture f;
            f.chain.text     = "to clear\n";
            f.chain.redacted = true;
            std::vector<std::string_view> const args;
            auto ctx = f.make_context(args, 0, dana::invocation_options{.chain = &f.chain});
            dana::invoke_tool(*clear_desc, ctx);
            check(f.chain.text.empty(), "clear empties chain text directly");
            check(!f.chain.redacted, "clear resets chain flags");
            check(ctx.clear_requested() && ctx.no_clipboard(), "clear sets dispatcher markers");

            bool args_threw = false;
            try {
                fixture                             bad;
                std::vector<std::string_view> const bad_args = {"extra"};
                auto                                bad_ctx  = bad.make_context(bad_args);
                dana::invoke_tool(*clear_desc, bad_ctx);
            } catch (dana::usage_error const&) {
                args_threw = true;
            }
            check(args_threw, "clear rejects arguments");
        }
    }

    void test_introspection_and_body_plan() {
        fixture                                   f;
        std::vector<std::string_view> const       args;
        dana::tool_descriptor const               d0{.name = "first"};
        dana::tool_descriptor const               d1{.name = "second"};
        dana::tool_descriptor const               d2{.name = "third"};
        std::vector<dana::tool_descriptor const*> plan{&d0, &d1, &d2};
        dana::chain_cursor                        cursor;
        cursor.plan                     = plan;
        cursor.index                    = 2;
        cursor.end                      = 3;
        cursor.run_step                 = [](std::size_t) {};
        auto                        ctx = f.make_context(args, 1, dana::invocation_options{.cursor = &cursor});
        dana::tool_descriptor const desc{.name = "second", .step_fn = &introspect_node};
        dana::invoke_tool(desc, ctx);
        check_equal(ctx.out(), "first|third|not-end|body-end", "neighbors and end introspection");
        check(cursor.index == 3, "cursor advanced to end");

        fixture                                body_f;
        std::array<dana::prompt_invocation, 2> body_inv;
        body_inv[0].name = "first";
        body_inv[1].name = "second";
        dana::chain_cursor body_cursor;
        body_cursor.plan      = plan;
        body_cursor.index     = 1;
        body_cursor.end       = 3;
        body_cursor.body_plan = std::span<dana::prompt_invocation const>(body_inv);
        std::vector<dana::tool_descriptor const*> body_descs{&d0, &d1};
        body_cursor.body_descs = body_descs;
        body_cursor.body_index = 0;
        body_cursor.body_end   = 2;
        auto body_ctx          = body_f.make_context(args, 0, dana::invocation_options{.cursor = &body_cursor});
        dana::tool_descriptor const body_desc{.name = "second", .step_fn = &introspect_node};
        dana::invoke_tool(body_desc, body_ctx);
        check_equal(body_ctx.out(), "none|second|not-end|body-not-end", "body plan neighbors and boundary");
    }

} // namespace

int main() {
    test_emit_and_accessors();
    test_head_presentation();
    test_cursor();
    test_chain_operations();
    test_adapter_parity();
    test_note_and_clear();
    test_introspection_and_body_plan();

    if (failures != 0) {
        std::cerr << failures << " context test(s) failed\n";
        return 1;
    }
    std::cout << "context tests passed\n";
    return 0;
}
