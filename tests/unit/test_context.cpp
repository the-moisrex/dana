// The merged context contract: middleware node invocation, typed output events,
// universal `--head` presentation filtering, cursor continuation, direct chain
// operations, adapter parity, and the migrated note/clear nodes.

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
        dana::result       out;

        dana::view make_view(std::vector<std::string_view> const& args, std::size_t index = 0) {
            return dana::view{
              .name   = name,
              .args   = dana::text::string_views(args),
              .text   = text,
              .index  = index,
              .body   = {},
              .prior_ = &prior,
              .env_   = &env,
              .in_    = &input,
              .chain  = &chain,
            };
        }
    };

    dana::node_task echo_node(dana::basic_context& ctx) {
        ctx.emit("out:");
        ctx.emit(std::string_view{ctx.name()});
        co_yield dana::err("err:");
        co_yield dana::err(std::string_view{ctx.args().empty() ? "" : ctx.args()[0]});
        co_await ctx.next();
    }

    dana::node_task head_node(dana::basic_context& ctx) {
        // Emit across chunks to verify the head limiter is streaming-safe.
        ctx.emit("a\nb\n");
        co_yield "c\nd\n";
        co_await ctx.next();
    }

    dana::node_task args_node(dana::basic_context& ctx) {
        std::string joined;
        for (auto const arg : ctx.args()) {
            if (!joined.empty()) {
                joined += '|';
            }
            joined.append(arg);
        }
        ctx.emit(joined);
        co_await ctx.next();
    }

    dana::node_task cursor_node(dana::basic_context& ctx) {
        ctx.emit(ctx.at_end() ? "end" : "not-end");
        co_await ctx.next();
        ctx.emit(ctx.at_end() ? "|end" : "|not-end");
        co_await ctx.next_all();
        ctx.emit(ctx.at_end() ? "|all-end" : "|all-not-end");
        co_await ctx.next(); // past-end is a no-op
        ctx.emit("|done");
    }

    dana::node_task chain_node(dana::basic_context& ctx) {
        ctx.append_context("added", false);
        ctx.replace_context("replaced\n\n");
        ctx.clear();
        ctx.append_context("after-clear", true);
        co_await ctx.next();
    }

    dana::node_task introspect_node(dana::basic_context& ctx) {
        auto const* prev = ctx.previous_tool();
        auto const* next = ctx.next_tool();
        std::string out;
        out += prev != nullptr ? prev->name : "none";
        out += "|";
        out += next != nullptr ? next->name : "none";
        out += ctx.at_end() ? "|end" : "|not-end";
        out += ctx.at_body_end() ? "|body-end" : "|body-not-end";
        ctx.emit(out);
        co_await ctx.next();
    }

    void legacy_head_tool(dana::view const& v, dana::result& r) {
        r.write_stdout("l1\nl2\nl3\n");
        r.out += "|args=" + std::to_string(v.args.size());
    }

    void legacy_echo(dana::view const& v, dana::result& r) {
        r.out           = "out:" + std::string(v.name);
        r.stderr_buffer = "err:" + std::string(v.args.empty() ? "" : v.args[0]);
    }

    dana::node_task middleware_echo(dana::basic_context& ctx) {
        ctx.emit("out:");
        ctx.emit(std::string_view{ctx.name()});
        co_yield dana::err("err:");
        co_yield dana::err(std::string_view{ctx.args().empty() ? "" : ctx.args()[0]});
        co_return;
    }

    void test_emit_and_accessors() {
        fixture                       f;
        std::vector<std::string_view> args = {"alpha", "beta"};
        auto                          view = f.make_view(args);
        f.out.stream.stream_stdout         = true;
        f.out.stream.stream_stderr         = true;
        std::string streamed_out;
        std::string streamed_err;
        f.out.stream.stdout_writer = [&](std::string_view chunk) {
            streamed_out.append(chunk);
        };
        f.out.stream.stderr_writer = [&](std::string_view chunk) {
            streamed_err.append(chunk);
        };

        dana::tool_descriptor desc{.name = "probe", .step_fn = &echo_node};
        dana::invoke_tool(desc, view, f.out);

        check_equal(f.out.out, "out:probe", "emit routes stdout");
        check_equal(f.out.stderr_buffer, "err:alpha", "yielded err routes stderr");
        check_equal(streamed_out, "out:probe", "emit tees stdout when streaming");
        check_equal(streamed_err, "err:alpha", "emit tees stderr when streaming");
        check(f.out.stdout_streamed && f.out.stderr_streamed, "streaming flags set");
    }

    void test_head_presentation() {
        fixture                       f;
        std::vector<std::string_view> args = {"--head", "2", "keep", "--", "--head", "9"};
        auto                          view = f.make_view(args);
        dana::tool_descriptor         desc{.name = "head", .step_fn = &head_node};
        dana::invoke_tool(desc, view, f.out);
        check_equal(f.out.out, "a\nb\n", "--head keeps the first N output lines");

        fixture                       zero;
        std::vector<std::string_view> zero_args = {"--head=0"};
        auto                          zero_view = zero.make_view(zero_args);
        dana::invoke_tool(desc, zero_view, zero.out);
        check_equal(zero.out.out, "", "--head=0 drops all output");

        fixture                       large;
        std::vector<std::string_view> large_args = {"--head", "10"};
        auto                          large_view = large.make_view(large_args);
        dana::invoke_tool(desc, large_view, large.out);
        check_equal(large.out.out, "a\nb\nc\nd\n", "--head larger than output keeps everything");

        fixture                       args_f;
        std::vector<std::string_view> raw       = {"one", "--head", "2", "two", "--", "--head", "3"};
        auto                          args_view = args_f.make_view(raw);
        dana::tool_descriptor         args_desc{.name = "args", .step_fn = &args_node};
        dana::invoke_tool(args_desc, args_view, args_f.out);
        check_equal(args_f.out.out, "one|two|--|--head|3", "--head stripped from args, -- stops parsing");

        bool missing_threw = false;
        try {
            fixture                       bad;
            std::vector<std::string_view> missing      = {"--head"};
            auto                          missing_view = bad.make_view(missing);
            dana::invoke_tool(args_desc, missing_view, bad.out);
        } catch (dana::usage_error const&) {
            missing_threw = true;
        }
        check(missing_threw, "missing --head value rejected");

        bool invalid_threw = false;
        try {
            fixture                       bad;
            std::vector<std::string_view> invalid      = {"--head=abc"};
            auto                          invalid_view = bad.make_view(invalid);
            dana::invoke_tool(args_desc, invalid_view, bad.out);
        } catch (dana::usage_error const&) {
            invalid_threw = true;
        }
        check(invalid_threw, "invalid --head value rejected");
    }

    void test_cursor() {
        fixture                       f;
        std::vector<std::string_view> args;
        auto                          view = f.make_view(args);
        std::vector<std::size_t>      steps;
        dana::chain_cursor            cursor;
        cursor.index    = 0;
        cursor.end      = 3;
        cursor.run_step = [&](std::size_t i) {
            steps.push_back(i);
        };
        dana::invocation_options options{.chain = &f.chain, .cursor = &cursor};
        dana::tool_descriptor    desc{.name = "cursor", .step_fn = &cursor_node};
        dana::invoke_tool(desc, view, f.out, options);
        check_equal(f.out.out, "not-end|not-end|all-end|done", "cursor advances monotonically");
        check(steps.size() == 3 && steps[0] == 0 && steps[1] == 1 && steps[2] == 2,
              "next() runs one step, next_all() runs the rest, past-end is a no-op");
        check(cursor.index == 3, "cursor ends at end");
    }

    void test_chain_operations() {
        fixture f;
        f.chain.text       = "old";
        f.chain.redacted   = true;
        f.chain.incomplete = true;
        std::vector<std::string_view> args;
        auto                          view = f.make_view(args);
        dana::tool_descriptor         desc{.name = "chain", .step_fn = &chain_node};
        dana::invoke_tool(desc, view, f.out, dana::invocation_options{.chain = &f.chain});
        check_equal(f.chain.text, "after-clear\n", "append/replace/clear mutate chain directly");
        check(f.chain.redacted, "append_context records redaction");
        check(!f.chain.incomplete, "replace_context clears taint");
        check(f.out.clear, "clear sets legacy dispatcher marker");

        dana::chain_state snapshot{.text = "snap\n", .known = {}, .redacted = false, .incomplete = false};
        dana::basic_context     ctx(view, dana::invocation_options{.chain = &f.chain});
        ctx.restore(snapshot);
        check_equal(f.chain.text, "snap\n", "restore replaces chain state");
        ctx.set_no_clipboard(true);
        ctx.set_silent(true);
        ctx.set_folded(true);
        auto released = ctx.release_result();
        check(released.no_clipboard && released.silent && released.folded, "result mutators reach context output");
    }

    void test_adapter_parity() {
        fixture                       legacy;
        std::vector<std::string_view> args        = {"alpha"};
        auto                          legacy_view = legacy.make_view(args);
        dana::tool_descriptor         legacy_desc{.name = "probe", .execute_fn = &legacy_echo};
        dana::invoke_tool(legacy_desc, legacy_view, legacy.out);

        fixture               modern;
        auto                  modern_view = modern.make_view(args);
        dana::tool_descriptor modern_desc{.name = "probe", .step_fn = &middleware_echo};
        dana::invoke_tool(modern_desc, modern_view, modern.out);

        check_equal(modern.out.out, legacy.out.out, "adapter parity: stdout");
        check_equal(modern.out.stderr_buffer, legacy.out.stderr_buffer, "adapter parity: stderr");
    }

    void test_note_and_clear() {
        auto const* note_desc = dana::find_tool("note");
        check(note_desc != nullptr && note_desc->step_fn != nullptr, "note is a middleware node");
        if (note_desc != nullptr) {
            fixture                       f;
            std::vector<std::string_view> args = {"hello"};
            auto                          view = f.make_view(args);
            dana::invoke_tool(*note_desc, view, f.out);
            check_equal(f.out.out, "\nhello\n\n", "note emits note text");

            fixture head_f;
            head_f.input.load("piped\n");
            std::vector<std::string_view> head_args = {"--head", "1"};
            auto                          head_view = head_f.make_view(head_args);
            dana::invoke_tool(*note_desc, head_view, head_f.out);
            check_equal(head_f.out.out, "piped\n", "note --head filters output only");

            fixture prepend_f;
            prepend_f.input.load("piped\n");
            std::vector<std::string_view> prepend_args = {"--prepend", "before"};
            auto                          prepend_view = prepend_f.make_view(prepend_args);
            dana::invoke_tool(*note_desc, prepend_view, prepend_f.out);
            check_equal(prepend_f.out.out, "before\n\npiped\n\n", "note --prepend orders note before stdin");
        }

        auto const* clear_desc = dana::find_tool("clear");
        check(clear_desc != nullptr && clear_desc->step_fn != nullptr, "clear is a middleware node");
        if (clear_desc != nullptr) {
            fixture f;
            f.chain.text     = "to clear\n";
            f.chain.redacted = true;
            std::vector<std::string_view> args;
            auto                          view = f.make_view(args);
            dana::invoke_tool(*clear_desc, view, f.out, dana::invocation_options{.chain = &f.chain});
            check(f.chain.text.empty(), "clear empties chain text directly");
            check(!f.chain.redacted, "clear resets chain flags");
            check(f.out.clear && f.out.no_clipboard, "clear sets dispatcher markers");

            bool args_threw = false;
            try {
                fixture                       bad;
                std::vector<std::string_view> bad_args = {"extra"};
                auto                          bad_view = bad.make_view(bad_args);
                dana::invoke_tool(*clear_desc, bad_view, bad.out);
            } catch (dana::usage_error const&) {
                args_threw = true;
            }
            check(args_threw, "clear rejects arguments");
        }
    }

    void test_introspection_and_body_plan() {
        fixture                       f;
        std::vector<std::string_view> args;
        auto                          view = f.make_view(args, 1);
        dana::tool_descriptor         d0{.name = "first"};
        dana::tool_descriptor         d1{.name = "second"};
        dana::tool_descriptor         d2{.name = "third"};
        std::vector<dana::tool_descriptor const*> plan{&d0, &d1, &d2};
        dana::chain_cursor cursor;
        cursor.plan    = plan;
        cursor.index   = 2;
        cursor.end     = 3;
        cursor.run_step = [](std::size_t) {};
        dana::tool_descriptor desc{.name = "second", .step_fn = &introspect_node};
        dana::invoke_tool(desc, view, f.out, dana::invocation_options{.cursor = &cursor});
        check_equal(f.out.out, "first|third|not-end|body-end", "neighbors and end introspection");
        check(cursor.index == 3, "cursor advanced to end");

        fixture body_f;
        dana::prompt_invocation body_inv[2];
        body_inv[0].name = "first";
        body_inv[1].name = "second";
        dana::chain_cursor body_cursor;
        body_cursor.plan      = plan;
        body_cursor.index     = 1;
        body_cursor.end       = 3;
        body_cursor.body_plan = std::span<dana::prompt_invocation const>(body_inv, 2);
        std::vector<dana::tool_descriptor const*> body_descs{&d0, &d1};
        body_cursor.body_descs = body_descs;
        body_cursor.body_index = 0;
        body_cursor.body_end   = 2;
        auto body_view = body_f.make_view(args, 0);
        dana::tool_descriptor body_desc{.name = "second", .step_fn = &introspect_node};
        dana::invoke_tool(body_desc, body_view, body_f.out, dana::invocation_options{.cursor = &body_cursor});
        check_equal(body_f.out.out, "none|second|not-end|body-not-end", "body plan neighbors and boundary");
    }

    void test_universal_head_on_legacy_tool() {
        fixture                       f;
        std::vector<std::string_view> args = {"--head", "2"};
        auto                          view = f.make_view(args);
        dana::tool_descriptor         desc{.name = "legacy", .execute_fn = &legacy_head_tool};
        dana::invoke_tool(desc, view, f.out);
        check_equal(f.out.out, "l1\nl2\n", "universal --head filters legacy output only");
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
    test_universal_head_on_legacy_tool();

    if (failures != 0) {
        std::cerr << failures << " context test(s) failed\n";
        return 1;
    }
    std::cout << "context tests passed\n";
    return 0;
}
