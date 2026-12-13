#include "tool_result.hpp"

namespace dana {

    std::string_view to_string(error_kind const value) noexcept {
        using enum error_kind;
        switch (value) {
            // todo: the values can be better.
            case none: return "none";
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

    bool ok(tool_result const& result) noexcept {
        return result.error == error_kind::none;
    }

    bool running(tool_result const& result) noexcept {
        return result.state == execution_state::running;
    }

} // namespace dana
