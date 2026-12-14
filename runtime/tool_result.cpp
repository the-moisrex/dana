#include "tool_result.hpp"

namespace dana {

    namespace {
        // The conventional shell status for an interrupted/cancelled command.
        constexpr int kCancelledExit = 130;
    } // namespace

    std::string_view to_string(tool_status const value) noexcept {
        using enum tool_status;
        switch (value) {
            case ok: return "ok";
            case running: return "running";
            case invalid_arguments: return "invalid_arguments";
            case unknown_tool: return "unknown_tool";
            case permission_denied: return "permission_denied";
            case cancelled: return "cancelled";
            case timeout: return "timeout";
            case transient_failure: return "transient_failure";
            case invalid_structured_output: return "invalid_structured_output";
            case resource_exhausted: return "resource_exhausted";
            case internal_error: return "internal_error";
            case unavailable: return "unavailable";
        }
        return "internal_error";
    }

    std::string_view default_message(tool_status const value) noexcept {
        using enum tool_status;
        switch (value) {
            case ok: return "ok";
            case running: return "running";
            case invalid_arguments: return "invalid arguments";
            case unknown_tool: return "unknown tool";
            case permission_denied: return "permission denied";
            case cancelled: return "cancelled";
            case timeout: return "timed out";
            case transient_failure: return "transient failure";
            case invalid_structured_output: return "invalid structured output";
            case resource_exhausted: return "resource exhausted";
            case internal_error: return "internal error";
            case unavailable: return "unavailable";
        }
        return "internal error";
    }

    int to_exit_code(tool_status const value) noexcept {
        using enum tool_status;
        switch (value) {
            case ok:
            case running: return 0;
            case cancelled: return kCancelledExit;
            case invalid_arguments:
            case unknown_tool:
            case unavailable: return 2;
            case permission_denied:
            case timeout:
            case transient_failure:
            case invalid_structured_output:
            case resource_exhausted:
            case internal_error: return 1;
        }
        return 1;
    }

    bool ok(tool_result const& result) noexcept {
        return result.status == tool_status::ok || result.status == tool_status::running;
    }

    bool running(tool_result const& result) noexcept {
        return result.status == tool_status::running;
    }

} // namespace dana
