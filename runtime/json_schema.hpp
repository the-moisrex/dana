#pragma once

// A deliberately small, strict JSON Schema validator.
//
// It exists so a declared `output_schema` (and every `json_blob` subschema) can
// be checked against the same rules the model is told about. The design is an
// allowlist: every keyword it understands is a deliberate, tested decision, and
// anything else is rejected at parse time rather than silently ignored. That is
// the difference between "the output is valid" and "we skipped a rule and called
// it valid".
//
// Supported keywords:
//   type, properties, required, items, enum, const, minimum, maximum,
//   minLength, maxLength, minItems, maxItems, additionalProperties (boolean).
// Ignored annotations: $schema, $id, $comment, title, description, default,
//   examples, deprecated, readOnly, writeOnly.
// Everything else is rejected.
//
// Precision: integer bounds keep int64/uint64 exactly and are never coerced
// through int64; mixed int/float comparison is exact for integral floats and
// falls back to `long double`. `minLength`/`maxLength` count Unicode code
// points, not UTF-8 bytes.

#include <cstddef>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

namespace dana::json_schema {

    inline constexpr std::size_t max_schema_bytes = std::size_t{64} * 1024;
    inline constexpr int         max_depth        = 32;

    class [[nodiscard]] Schema {
      public:
        Schema() = default;

        // Parse and validate a schema. Throws `usage_error` for malformed JSON,
        // an unsupported keyword, a contradictory bound, or an over-limit schema.
        static Schema parse(nlohmann::json value);
        static Schema parse_literal(std::string_view text);

        // Validate `value`. Throws `usage_error` with a path on the first miss.
        void validate(nlohmann::json const& value) const;

        // Non-throwing convenience used by the alignment test.
        [[nodiscard]] bool accepts(nlohmann::json const& value) const noexcept;

        [[nodiscard]] nlohmann::json const& value() const noexcept {
            return schema_;
        }

      private:
        nlohmann::json schema_ = nlohmann::json::object();
    };

} // namespace dana::json_schema
