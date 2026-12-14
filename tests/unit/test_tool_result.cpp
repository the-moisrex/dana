// The canonical result type: one typed status, the three-way structured value
// and the running/completed distinction. Transports and retry logic switch on
// these, never on a message substring.
#include "../../runtime/tool_result.hpp"

#include <cstdio>
#include <nlohmann/json.hpp>
#include <print>
#include <string>
#include <string_view>

using namespace dana;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    void test_status_names() {
        check(std::string_view(to_string(tool_status::ok)) == "ok", "name: ok");
        check(std::string_view(to_string(tool_status::running)) == "running", "name: running");
        check(std::string_view(to_string(tool_status::invalid_arguments)) == "invalid_arguments",
              "name: invalid_arguments");
        check(std::string_view(to_string(tool_status::unknown_tool)) == "unknown_tool", "name: unknown_tool");
        check(std::string_view(to_string(tool_status::permission_denied)) == "permission_denied",
              "name: permission_denied");
        check(std::string_view(to_string(tool_status::cancelled)) == "cancelled", "name: cancelled");
        check(std::string_view(to_string(tool_status::timeout)) == "timeout", "name: timeout");
        check(std::string_view(to_string(tool_status::transient_failure)) == "transient_failure",
              "name: transient_failure");
        check(std::string_view(to_string(tool_status::invalid_structured_output)) == "invalid_structured_output",
              "name: invalid_structured_output");
        check(std::string_view(to_string(tool_status::resource_exhausted)) == "resource_exhausted",
              "name: resource_exhausted");
        check(std::string_view(to_string(tool_status::internal_error)) == "internal_error", "name: internal_error");
        check(std::string_view(to_string(tool_status::unavailable)) == "unavailable", "name: unavailable");
    }

    void test_default_messages_and_exit_codes() {
        check(default_message(tool_status::invalid_arguments) == "invalid arguments", "message: invalid arguments");
        check(default_message(tool_status::permission_denied) == "permission denied", "message: permission denied");
        check(default_message(tool_status::timeout) == "timed out", "message: timeout");

        check(to_exit_code(tool_status::ok) == 0, "exit: ok");
        check(to_exit_code(tool_status::running) == 0, "exit: running");
        check(to_exit_code(tool_status::invalid_arguments) == 2, "exit: invalid_arguments");
        check(to_exit_code(tool_status::unknown_tool) == 2, "exit: unknown_tool");
        check(to_exit_code(tool_status::unavailable) == 2, "exit: unavailable");
        check(to_exit_code(tool_status::cancelled) == 130, "exit: cancelled");
        check(to_exit_code(tool_status::permission_denied) == 1, "exit: permission_denied");
        check(to_exit_code(tool_status::internal_error) == 1, "exit: internal_error");
    }

    void test_ok_and_running() {
        tool_result result;
        check(ok(result), "ok: a default result is ok");
        check(!running(result), "running: a default result is completed");

        result.status = tool_status::timeout;
        check(!ok(result), "ok: a typed failure is not ok");

        result.status = tool_status::running;
        check(running(result), "running: running status");
        check(ok(result), "ok: a running job is not a failure");
    }

    void test_three_way_value() {
        tool_result no_value;
        check(!no_value.value.has_value(), "value: nullopt means no structured value");

        tool_result json_null;
        json_null.value = nlohmann::json(nullptr);
        check(json_null.value.has_value(), "value: an engaged optional is present");
        check(json_null.value->is_null(), "value: the structured value can be JSON null");

        tool_result object;
        object.value = nlohmann::json{
          {"k", 1}
        };
        check(object.value.has_value() && *object.value ==
                                            nlohmann::json{
                                              {"k", 1}
        },
              "value: object round-trips");
    }

    void test_identity_fields() {
        tool_result result;
        result.call_id = "call_0_1";
        result.name    = "read";
        result.status  = tool_status::invalid_arguments;
        check(result.call_id == "call_0_1", "identity: call id");
        check(result.name == "read", "identity: name");
        check(result.status == tool_status::invalid_arguments, "identity: status");
    }

} // namespace

int main() {
    test_status_names();
    test_default_messages_and_exit_codes();
    test_ok_and_running();
    test_three_way_value();
    test_identity_fields();

    if (failures != 0) {
        std::println(stderr, "{} check(s) failed", failures);
        return 1;
    }
    std::println("test_tool_result: all checks passed");
    return 0;
}
