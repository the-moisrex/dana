// runtime/finalize: run each descriptor's post-chain hook once, in argv order,
// deduplicated, and fold the first non-zero exit code. The hooks are attached to
// test-only prompts so the real catalog is untouched.
#include "../../runtime/finalize.hpp"
#include "../../runtime/stage.hpp"
#include "../../runtime/tool_registry.hpp"

#include <cstdio>
#include <ostream>
#include <print>
#include <string>
#include <string_view>
#include <vector>

using namespace dana;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    std::vector<std::string>& calls() {
        static std::vector<std::string> value;
        return value;
    }

    dana::node_task execute_stub() {
        co_return;
    }

    std::string render_help_stub() {
        return {};
    }

    void finalize_a(finalize_view const& hook_view) {
        calls().emplace_back("a");
        check(known_of(hook_view).get(fact_keys::commit_apply).has_value(), "a: sees the final facts");
    }

    void finalize_b(finalize_view const&) {
        calls().emplace_back("b");
    }

    void finalize_fail(finalize_view const&) {
        calls().emplace_back("fail");
        throw soft_error{"test finalize: boom\n"};
    }

    DANA_TOOL({
      .name           = "test.finalize.a",
      .summary        = "test",
      .render_help_fn = &render_help_stub,
      .step_fn        = &execute_stub,
      .finalize       = &finalize_a,
      .category       = tool_category::other,
    });
    DANA_TOOL({
      .name           = "test.finalize.b",
      .summary        = "test",
      .render_help_fn = &render_help_stub,
      .step_fn        = &execute_stub,
      .finalize       = &finalize_b,
      .category       = tool_category::other,
    });
    DANA_TOOL({
      .name           = "test.finalize.fail",
      .summary        = "test",
      .render_help_fn = &render_help_stub,
      .step_fn        = &execute_stub,
      .finalize       = &finalize_fail,
      .category       = tool_category::other,
    });

    void test_runs_in_order_and_dedups() {
        calls().clear();
        std::vector<finalize_target> const targets{
          {.desc = find_tool("test.finalize.a"), .args = {}},
          {.desc = find_tool("test.finalize.b"), .args = {}},
          {.desc = find_tool("test.finalize.a"), .args = {}},
          {                     .desc = nullptr, .args = {}},
        };
        facts             known;
        environment const env;
        known.set(fact_keys::commit_apply, "index");

        int const code = run_finalizers(targets, env, known, {}, false);

        check(code == 0, "success -> exit 0");
        check(calls().size() == 2, "each descriptor runs once");
        check(calls().size() == 2 && calls().at(0) == "a" && calls().at(1) == "b", "hooks run in argv order");
    }

    void test_error_sets_code_and_continues() {
        calls().clear();
        std::vector<finalize_target> const targets{
          {.desc = find_tool("test.finalize.fail"), .args = {}},
          {   .desc = find_tool("test.finalize.b"), .args = {}},
        };
        facts const       known;
        environment const env;

        int const code = run_finalizers(targets, env, known, {}, false);

        check(code == 1, "soft_error -> exit 1");
        check(calls().size() == 2, "a later hook still runs");
        check(calls().size() == 2 && calls().at(0) == "fail" && calls().at(1) == "b", "order survives a failure");
    }

    void test_no_hooks_is_a_noop() {
        calls().clear();
        // A prompt with no hook is skipped; `summarize` has none.
        std::vector<finalize_target> const none{
          {.desc = find_tool("summarize"), .args = {}},
        };
        facts const       known;
        environment const env;
        check(run_finalizers(none, env, known, {}, false) == 0, "no hook -> 0");
        check(calls().empty(), "no hook -> nothing ran");
    }

} // namespace

int main() {
    test_runs_in_order_and_dedups();
    test_error_sets_code_and_continues();
    test_no_hooks_is_a_noop();

    if (failures == 0) {
        std::printf("all finalize tests passed\n");
        return 0;
    }
    return 1;
}
