#include "tool_result.hpp"

namespace dana {

    char const* error_kind_name(error_kind value) noexcept {
        switch (value) {
            case error_kind::none: return "none";
            case error_kind::invalid_arguments: return "invalid_arguments";
            case error_kind::unknown_tool: return "unknown_tool";
            case error_kind::permission_denied: return "permission_denied";
            case error_kind::cancelled: return "cancelled";
            case error_kind::timeout: return "timeout";
            case error_kind::transient_failure: return "transient_failure";
            case error_kind::invalid_structured_output: return "invalid_structured_output";
            case error_kind::resource_exhausted: return "resource_exhausted";
            case error_kind::internal_error: return "internal_error";
            case error_kind::unavailable: return "unavailable";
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
