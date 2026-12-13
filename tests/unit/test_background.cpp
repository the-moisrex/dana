// The background-shell supervisor: a job starts, runs detached, and reports its
// output and exit code when waited on. No provider or agent loop is involved.

#include "../../runtime/background.hpp"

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

    void test_start_and_wait() {
        std::string error;
        auto const  id = dana::background::start("printf 'hello\\n'", "/tmp", error);
        check(!id.empty(), "start returns an id");
        check(error.empty(), "start has no error");
        check(id.starts_with("shell_"), "id is a shell handle");

        auto const result = dana::background::wait(id);
        check(result.has_value(), "wait returns the job");
        if (result) {
            check(result->exit_code == 0, "the job exits successfully");
            check(result->output == "hello\n", "the output is captured");
        }
        check(!dana::background::wait(id).has_value(), "a settled job is removed");
    }

    void test_failure_exit_code() {
        std::string error;
        auto const  id = dana::background::start("exit 7", "/tmp", error);
        check(!id.empty(), "failing job starts");
        auto const result = dana::background::wait(id);
        check(result.has_value(), "failing job is reaped");
        if (result) {
            check(result->exit_code == 7, "the exit code is reported");
        }
    }

} // namespace

int main() {
    test_start_and_wait();
    test_failure_exit_code();
    return failures == 0 ? 0 : 1;
}
