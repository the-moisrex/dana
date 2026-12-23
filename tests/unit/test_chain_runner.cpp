// The shared in-process chain runner: output capture, fact propagation,
// cancellation (boundary and mid-command) and chain-scope inheritance.

#include "../../runtime/cancel.hpp"
#include "../../runtime/chain_runner.hpp"
#include "../../runtime/facts.hpp"
#include "../../runtime/progress.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace {

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    void check_contains(std::string_view actual, std::string_view needle, std::string_view what) {
        if (!actual.contains(needle)) {
            std::cerr << "FAIL: " << what << "\n  missing: " << needle << "\n  actual:  " << actual << '\n';
            ++failures;
        }
    }

    struct run_result {
        dana::chain_run_result result;
        std::string            out;
        std::string            err;
    };

    run_result run(std::vector<std::string> tokens,
                   dana::chain_scope*       scope      = nullptr,
                   std::string              stdin_text = {},
                   bool                     has_stdin  = false,
                   dana::facts              inherited  = {}) {
        run_result          value;
        dana::chain_request request;
        request.tokens              = std::move(tokens);
        request.record_history      = false;
        request.expand_prompt_files = false;
        request.stdin_text          = std::move(stdin_text);
        request.has_stdin           = has_stdin;
        request.inherited_facts     = std::move(inherited);
        request.scope               = scope;
        request.output.write_stdout = [&value](std::string_view text) {
            value.out.append(text);
        };
        request.output.write_stderr = [&value](std::string_view text) {
            value.err.append(text);
        };
        request.output.copy_clipboard = [](std::string_view) {};
        value.result                  = dana::run_chain(std::move(request));
        return value;
    }

    void test_simple_chain() {
        auto const value = run({".note", "hello"});
        check(value.result.exit_code == 0, "simple chain exits 0");
        check(!value.result.cancelled, "simple chain is not cancelled");
        check(!value.result.incomplete, "simple chain is complete");
        check_contains(value.out, "hello", "simple chain writes stdout");
        check(value.err.empty(), "simple chain writes no stderr");
    }

    void test_stdin_and_facts() {
        dana::facts inherited;
        inherited.set(dana::fact_keys::included_files, "prior-pattern");

        auto const value = run({".note", "hello"}, nullptr, "piped", true, inherited);
        check(value.result.exit_code == 0, "stdin chain exits 0");
        check_contains(value.out, "piped", "stdin reaches the chain");
        check_contains(value.out, "hello", "note reaches the chain");
        auto const kept = value.result.effective_facts.get(dana::fact_keys::included_files);
        check(kept && *kept == "prior-pattern", "inherited facts survive the run");

        auto const published = run({".files.only", "*.cpp"});
        check(published.result.exit_code == 0, "files.only chain exits 0");
        auto const fact = published.result.effective_facts.get(dana::fact_keys::included_files);
        check(fact && fact->contains("*.cpp"), "a segment's published fact is returned");
    }

    void test_scope_child() {
        dana::chain_scope scope;
        scope.session_id      = "session-1";
        scope.history_parent  = "parent-0";
        scope.history_current = "current-1";
        scope.depth           = 2;
        scope.reply_actor     = "ai.openai.plain";
        scope.reply_answer    = "answer";
        scope.active_agent    = "build";
        scope.published_agent = "plan";
        scope.yes             = true;
        scope.grants          = {"git", "cmake"};
        scope.on_progress     = [](dana::progress_event const&) {};

        auto const nested = scope.child();
        check(nested.inner, "child scope is inner");
        check(nested.depth == 3, "child scope bumps depth");
        check(nested.session_id == "session-1", "child scope keeps the session id");
        check(nested.history_parent == "current-1", "child history parents to the current run");
        check(nested.history_current.empty(), "child history starts without a current run");
        check(nested.reply_actor == scope.reply_actor, "child scope keeps reply actor");
        check(nested.reply_answer == scope.reply_answer, "child scope keeps reply answer");
        check(nested.active_agent == "build", "child scope keeps the active agent");
        check(nested.published_agent == "plan", "child scope keeps the published agent");
        check(nested.yes && scope.yes, "child scope keeps yes");
        check(nested.grants == scope.grants, "child scope keeps grants");
        check(static_cast<bool>(nested.on_progress), "child scope keeps progress callback");

        dana::chain_scope no_current;
        no_current.history_parent  = "parent-0";
        no_current.history_current = "";
        auto const orphan          = no_current.child();
        check(orphan.history_parent == "parent-0", "child without a current run keeps the parent");
    }

    void test_boundary_cancellation() {
        dana::cancel_source source;
        dana::chain_scope   scope;
        scope.cancel = source.token();
        source.cancel();

        auto const value = run({".note", "hello"}, &scope);
        check(value.result.cancelled, "pre-cancelled scope reports cancelled");
        check(value.out.empty(), "pre-cancelled scope runs no segment");
    }

    void test_mid_command_cancellation() {
        auto const      marker = std::filesystem::temp_directory_path() / "dana-chain-runner-cancel-marker";
        std::error_code ec;
        std::filesystem::remove(marker, ec);

        dana::cancel_source source;
        dana::chain_scope   scope;
        scope.cancel = source.token();

        std::string const command = "touch " + marker.string() + " && sleep 5";
        std::thread       canceller([&] {
            for (int i = 0; i < 200; ++i) {
                if (std::filesystem::exists(marker, ec)) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            source.cancel();
        });

        auto const value = run({".cli", command}, &scope);
        canceller.join();
        std::filesystem::remove(marker, ec);

        check(value.result.cancelled, "cancellation during a command reports cancelled");
        check(value.result.exit_code == 130, "cancelled command exits 130");
    }

    void test_progress_events() {
        bool              saw_folded = false;
        dana::chain_scope scope;
        scope.on_progress = [&saw_folded](dana::progress_event const& event) {
            if (std::holds_alternative<dana::output_folded_event>(event)) {
                saw_folded = true;
            }
        };

        auto const value = run({".cli", "printf hi"}, &scope);
        check(value.result.exit_code == 0, "cli chain exits 0");
        check_contains(value.out, "hi", "cli chain captures output");
        check(saw_folded, "scope receives typed progress events");
    }

} // namespace

int main() {
    test_simple_chain();
    test_stdin_and_facts();
    test_scope_child();
    test_boundary_cancellation();
    test_mid_command_cancellation();
    test_progress_events();

    if (failures != 0) {
        std::cerr << failures << " chain runner check(s) failed\n";
        return 1;
    }
    std::cout << "test_chain_runner: ok\n";
    return 0;
}
