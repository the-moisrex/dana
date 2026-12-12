#pragma once

// The agent's own execution gate, run before the global policy engine. An agent
// composes the predicate it needs; the policy engine stays the second gate.

#include "../runtime/tool_call.hpp"

#include <functional>
#include <string>

namespace dana::agents {

    struct [[nodiscard]] permission_gate {
        // Returning false with a reason rejects the call. Empty allows every call.
        std::function<bool(tool_call::call const&, std::string&)> predicate;

        [[nodiscard]] bool allow(tool_call::call const& call, std::string& reason) const {
            return !predicate || predicate(call, reason);
        }
    };

} // namespace dana::agents
