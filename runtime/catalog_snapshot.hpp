#pragma once

// The tools advertised for one turn, frozen when the turn starts.
//
// A dynamic catalog (facts, availability hooks, a future MCP server) can change
// between turns. Freezing the advertised set lets execution tell a call the
// model was given from one it invented, and detect a tool that changed or
// disappeared while the turn was in flight.
//
// Validation is deliberately one-sided: a tool that *was* advertised but is now
// gone or different is `unavailable`; a tool that was never advertised is not
// rejected here. Catalog omission is not authorization, so a direct call to a
// hidden tool still goes through the policy engine.

#include "prompt_registry.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace dana {

    struct [[nodiscard]] catalog_entry {
        std::string name;
        // Fingerprint of the canonical input schema (not the description).
        std::string fingerprint;
    };

    struct [[nodiscard]] catalog_snapshot {
        std::vector<catalog_entry> entries;

        [[nodiscard]] catalog_entry const* find(std::string_view name) const;

        [[nodiscard]] bool contains(std::string_view name) const {
            return find(name) != nullptr;
        }
    };

    // Fingerprint of a descriptor's canonical input schema. Empty when the
    // prompt is not callable (it declares no input schema).
    [[nodiscard]] std::string tool_schema_fingerprint(prompt_descriptor const& desc);

} // namespace dana
