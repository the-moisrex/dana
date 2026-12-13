#pragma once

// Model-facing JSON Schema normalization.
//
// Providers receive the tool schemas verbatim, and a schema that is
// semantically identical but textually different busts the prompt cache. This
// pass makes the wire form canonical:
//
//   * local `$defs` references are inlined when acyclic (recursive refs stay),
//   * `allOf` is flattened when the members do not collide,
//   * unused `$defs` are dropped,
//   * safe-integer `minimum`/`maximum` noise is removed.
//
// It never changes the accepted value set. Anything it cannot prove safe is
// left exactly as written.

#include <nlohmann/json.hpp>

namespace dana::schema_normalize {

    // Return a normalized copy of `schema`. Non-object input is returned as-is.
    [[nodiscard]] nlohmann::json normalize(nlohmann::json schema);

} // namespace dana::schema_normalize
