// The extracted step-boundary state machine: input materialization and every
// merge/failure/restore/clear/passthrough rule.

#include "../../runtime/step_boundary.hpp"

#include <iostream>
#include <string>
#include <string_view>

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

    dana::segment_outcome success(std::string out, bool redacted = false) {
        dana::segment_outcome outcome;
        outcome.out      = std::move(out);
        outcome.redacted = redacted;
        return outcome;
    }

    void test_materialize_input() {
        dana::chain_state state;
        state.text                  = "context\n";
        bool                pending = true;
        dana::step_boundary boundary(state, pending);
        dana::step_input    input{
          .stdin_text    = "piped\n",
          .stdin_pending = true,
          .keeps_stdin   = false,
          .stream_output = true,
          .inner_process = true,
          .options       = {},
        };
        auto text = boundary.materialize_input(input);
        check_equal(text, "piped\n\ncontext", "pending stdin is prepended");
        check(!pending, "pending stdin is spent");
        check_equal(state.text, "context\n", "streaming sink leaves context alone");
    }

    void test_silent_sink_keeps_stdin_in_context() {
        dana::chain_state state;
        state.text                  = "context\n";
        bool                pending = true;
        dana::step_boundary boundary(state, pending);
        dana::step_input    input{
          .stdin_text    = "piped\n",
          .stdin_pending = true,
          .keeps_stdin   = false,
          .stream_output = false,
          .inner_process = true,
          .options       = {},
        };
        auto text = boundary.materialize_input(input);
        check_equal(text, "piped\n\ncontext", "silent sink sees the pending stdin");
        check_equal(state.text, "piped\n\ncontext", "silent sink folds stdin into context");
    }

    void test_keeps_stdin() {
        dana::chain_state state;
        state.text                  = "context\n";
        bool                pending = true;
        dana::step_boundary boundary(state, pending);
        dana::step_input    input{
          .stdin_text    = "piped\n",
          .stdin_pending = true,
          .keeps_stdin   = true,
          .stream_output = true,
          .inner_process = true,
          .options       = {},
        };
        auto text = boundary.materialize_input(input);
        check_equal(text, "context\n", "keeps_stdin sink does not consume the pipe");
        check(pending, "pipe stays pending");
    }

    void test_redaction_legend() {
        dana::chain_state state;
        state.text                  = "context\n";
        state.redacted              = true;
        bool                pending = false;
        dana::step_boundary boundary(state, pending);
        dana::step_input    input;
        input.inner_process = false;
        auto text           = boundary.materialize_input(input);
        check(text.find("redacted") != std::string_view::npos || text.find("REDACTED") != std::string_view::npos,
              "redacted context gets a legend");
    }

    void test_success_replace_and_append() {
        dana::chain_state state;
        state.text                  = "old\n";
        bool                pending = false;
        dana::step_boundary boundary(state, pending);
        dana::sink_options  opts;

        auto result = boundary.apply(success("new\n", true), opts, false);
        check(!result.abort, "success does not abort");
        check_equal(result.merge, "replace", "default merge is replace");
        check_equal(state.text, "new\n", "replace stores stripped output with newline");
        check(state.redacted, "replace carries redaction");

        result = boundary.apply(success("more\n"), opts, true);
        check_equal(result.merge, "append", "append_context uses append merge");
        check_equal(state.text, "new\n\nmore\n", "append adds a blank line");
    }

    void test_passthrough_and_clear_and_restore() {
        dana::chain_state state;
        state.text                  = "old\n";
        bool                pending = false;
        dana::step_boundary boundary(state, pending);
        dana::sink_options  opts;

        auto result = boundary.apply(success("\n"), opts, false);
        check_equal(result.merge, "passthrough", "empty output is passthrough");
        check_equal(state.text, "old\n", "passthrough keeps context");

        dana::segment_outcome cleared = success("");
        cleared.clear                 = true;
        result                        = boundary.apply(cleared, opts, false);
        check_equal(result.merge, "clear", "clear merge label");
        check(state.text.empty(), "clear empties context");

        dana::chain_state snapshot;
        snapshot.text                  = "snap\n";
        snapshot.redacted              = true;
        dana::segment_outcome restored = success("");
        restored.restore               = snapshot;
        result                         = boundary.apply(restored, opts, false);
        check_equal(result.merge, "replace", "restore merge label");
        check_equal(state.text, "snap\n", "restore replaces state");
        check(state.redacted, "restore copies redaction");
    }

    void test_failure_policies() {
        dana::chain_state state;
        state.text                    = "old\n";
        bool                  pending = false;
        dana::step_boundary   boundary(state, pending);
        dana::segment_outcome failed = success("partial\n");
        failed.failed                = true;

        dana::sink_options abort_opts;
        abort_opts.failure = dana::sink_failure::abort;
        auto result        = boundary.apply(failed, abort_opts, false);
        check(result.abort, "abort policy aborts");
        check_equal(result.merge, "abort", "abort merge label");
        check_equal(state.text, "old\n", "abort leaves context intact");

        dana::sink_options skip_opts;
        skip_opts.failure = dana::sink_failure::skip;
        result            = boundary.apply(failed, skip_opts, false);
        check(!result.abort, "skip policy does not abort");
        check_equal(result.merge, "skip", "skip merge label");
        check_equal(state.text, "old\n", "skip leaves context intact");

        dana::sink_options proceed_opts;
        proceed_opts.failure = dana::sink_failure::proceed;
        result               = boundary.apply(failed, proceed_opts, false);
        check_equal(result.merge, "replace", "continue with output replaces");
        check_equal(state.text, "partial\n", "continue keeps partial output");
        check(state.incomplete, "continue keeps taint");

        auto silent_failed = failed;
        silent_failed.out.clear();
        result = boundary.apply(silent_failed, proceed_opts, false);
        check_equal(result.merge, "skip", "continue without output skips");
    }

} // namespace

int main() {
    test_materialize_input();
    test_silent_sink_keeps_stdin_in_context();
    test_keeps_stdin();
    test_redaction_legend();
    test_success_replace_and_append();
    test_passthrough_and_clear_and_restore();
    test_failure_policies();

    if (failures != 0) {
        std::cerr << failures << " step boundary test(s) failed\n";
        return 1;
    }
    std::cout << "step boundary tests passed\n";
    return 0;
}
