// Registration-time hooks: deterministic order, per-invocation filter state,
// on_tool pre/post around every invocation, typed output filters, and on_exit.

#include "../../runtime/basic_context.hpp"
#include "../../runtime/hook_registry.hpp"
#include "../../runtime/invoke.hpp"
#include "../../runtime/tool_registry.hpp"

#include <iostream>
#include <memory>
#include <string>
#include <string_view>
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

    std::vector<std::string> order;

    dana::node_task probe_node(dana::basic_context& ctx) {
        ctx.emit("one\n");
        ctx.emit("two\n");
        co_yield dana::err("err\n");
        co_await ctx.next();
    }

    struct fixture {
        dana::facts        prior;
        dana::environment  env;
        dana::stdin_source input;
        dana::result       out;

        dana::view make_view(std::vector<std::string_view> const& args = {}) {
            return dana::view{
              .name   = "probe",
              .args   = dana::text::string_views(args),
              .text   = {},
              .index  = 0,
              .body   = {},
              .prior_ = &prior,
              .env_   = &env,
              .in_    = &input,
            };
        }
    };

    void test_hook_order_and_pipelines() {
        order.clear();
        dana::register_tool_hook(dana::tool_hook{
          .pre  = [](dana::basic_context&) { order.emplace_back("pre1"); },
          .post = [](dana::basic_context&) { order.emplace_back("post1"); },
        });
        dana::register_tool_hook(dana::tool_hook{
          .pre  = [](dana::basic_context&) { order.emplace_back("pre2"); },
          .post = [](dana::basic_context&) { order.emplace_back("post2"); },
        });
        dana::register_output_filter([](dana::basic_context&) {
            struct state {
                std::size_t chunks = 0;
            };
            auto st = std::make_shared<state>();
            return [st](dana::basic_context&, dana::output_stream const stream, std::string& chunk) {
                if (stream == dana::output_stream::out) {
                    ++st->chunks;
                    chunk = "[" + std::to_string(st->chunks) + "]" + chunk;
                }
            };
        });
        dana::register_input_filter([](dana::basic_context&) {
            return [](dana::basic_context&, std::string& text) {
                text += "!";
            };
        });

        fixture                       f;
        auto                          view = f.make_view();
        dana::tool_descriptor         desc{.name = "probe", .step_fn = &probe_node};
        dana::invoke_tool(desc, view, f.out);

        check(order.size() == 4, "hooks run");
        if (order.size() == 4) {
            check_equal(order[0], "pre1", "first pre");
            check_equal(order[1], "pre2", "second pre");
            check_equal(order[2], "post2", "first post is reverse registration order");
            check_equal(order[3], "post1", "second post is reverse registration order");
        }
        check_equal(f.out.out, "[1]one\n[2]two\n", "output filter transforms each out chunk");
        check_equal(f.out.stderr_buffer, "err\n", "err chunk not touched by out filter");
    }

    void test_exit_hooks() {
        order.clear();
        dana::register_exit_hook([](dana::exit_info const& info) {
            order.emplace_back("exit:" + std::to_string(info.exit_code));
        });
        dana::register_exit_hook([](dana::exit_info const& info) {
            order.emplace_back("exit2:" + std::to_string(info.exit_code));
        });
        dana::exit_info info;
        info.exit_code = 7;
        dana::run_exit_hooks(info);
        check(order.size() == 2, "exit hooks run");
        if (order.size() == 2) {
            check_equal(order[0], "exit:7", "exit hook order 1");
            check_equal(order[1], "exit2:7", "exit hook order 2");
        }
    }

} // namespace

int main() {
    test_hook_order_and_pipelines();
    test_exit_hooks();

    if (failures != 0) {
        std::cerr << failures << " hook test(s) failed\n";
        return 1;
    }
    std::cout << "hook tests passed\n";
    return 0;
}
