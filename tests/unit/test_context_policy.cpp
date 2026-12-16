// Agent-owned context policy: explicit chat handoff framing/bounds and the
// proactive chat-context budget check.

#include "../../agents/context_policy.hpp"

#include <iostream>
#include <string>
#include <string_view>

namespace {

    constexpr std::size_t kHandoffBytes   = 4096;
    constexpr std::size_t kBoundedBytes   = 2000;
    constexpr std::size_t kBudgetContext  = 1000;
    constexpr std::size_t kBudgetReserved = 100;
    constexpr std::size_t kBudgetMargin   = 100;
    constexpr std::size_t kLargeHistory   = 4000;
    constexpr std::size_t kTinyContext    = 100;

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    void check_contains(std::string_view haystack, std::string_view needle, std::string_view what) {
        if (!haystack.contains(needle)) {
            std::cerr << "FAIL: " << what << "\n  missing: " << needle << '\n';
            ++failures;
        }
    }

    struct fake_conversation final : dana::ai::conversation {
        explicit fake_conversation(std::string_view history_text)
          : dana::ai::conversation(dana::ai::session::match{}, "m", make_options(history_text)) {}

        static dana::ai::open_options make_options(std::string_view history_text) {
            dana::ai::open_options options;
            if (!history_text.empty()) {
                options.history = nlohmann::json::array({
                  {{"role", "user"}, {"text", std::string(history_text)}},
                });
            }
            return options;
        }

        void send(std::string_view, dana::text::string_views, dana::ai::event_sink const& sink) override {
            sink(dana::ai::text("ok"));
            sink(dana::ai::done());
        }
    };

    void test_handoff_framing_and_bounds() {
        std::string const handoff = dana::agents::build_chat_handoff({
          .setup              = "AGENT SETUP\nTOOL CATALOG",
          .original_task      = "fix the parser bug",
          .last_answer        = "I edited parser.cpp",
          .recent_tool_blocks = "### Tool: read\nparser.cpp",
          .next_step          = "run the tests",
          .max_bytes          = kHandoffBytes,
        });
        check_contains(handoff, "Continuation in a fresh chat", "handoff: continuation header");
        check_contains(handoff, "not the original transcript", "handoff: explicit excerpt framing");
        check_contains(handoff, "AGENT SETUP", "handoff: setup is repeated");
        check_contains(handoff, "fix the parser bug", "handoff: original task is preserved");
        check_contains(handoff, "I edited parser.cpp", "handoff: latest answer is preserved");
        check_contains(handoff, "### Tool: read", "handoff: recent tool evidence is preserved");
        check_contains(handoff, "run the tests", "handoff: next step is preserved");

        std::string const huge(20'000, 'x');
        std::string const bounded = dana::agents::build_chat_handoff({
          .setup              = huge,
          .original_task      = "task",
          .last_answer        = huge,
          .recent_tool_blocks = huge,
          .next_step          = huge,
          .max_bytes          = kBoundedBytes,
        });
        check(bounded.size() <= kBoundedBytes, "handoff: respects max_bytes");
        check_contains(bounded, "Continuation in a fresh chat", "handoff: bounded keeps framing");
        check_contains(bounded, "task", "handoff: bounded keeps short task");
    }

    void test_proactive_budget() {
        dana::agents::chat_context_policy policy;
        policy.context_tokens      = kBudgetContext;
        policy.reserved_completion = kBudgetReserved;
        policy.safety_margin       = kBudgetMargin;

        fake_conversation const empty("");
        check(!policy.proactive_needed(empty, "hello"), "proactive: empty history never triggers");

        fake_conversation const small("hello");
        check(!policy.proactive_needed(small, "next"), "proactive: small history fits");

        fake_conversation const large(std::string(kLargeHistory, 'a'));
        check(policy.proactive_needed(large, "next"), "proactive: oversized history triggers");

        policy.context_tokens      = kTinyContext;
        policy.reserved_completion = kBudgetReserved;
        policy.safety_margin       = kBudgetMargin;
        check(!policy.proactive_needed(large, "next"), "proactive: zero available budget disables");
    }

    void test_handoff_cap() {
        dana::agents::chat_context_policy policy;
        policy.max_handoffs = 2;
        check(policy.can_handoff(), "cap: initially can hand off");
        policy.note_handoff();
        check(policy.can_handoff(), "cap: second handoff allowed");
        policy.note_handoff();
        check(!policy.can_handoff(), "cap: bounded handoffs");
    }

} // namespace

int main() {
    test_handoff_framing_and_bounds();
    test_proactive_budget();
    test_handoff_cap();

    if (failures != 0) {
        std::cerr << failures << " context policy test(s) failed\n";
        return 1;
    }
    std::cout << "context policy tests passed\n";
    return 0;
}
