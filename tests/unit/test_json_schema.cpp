// The strict JSON Schema validator: the allowlist, the precision rules and the
// code-point length semantics. This is the contract `output_schema` and every
// `json_blob` subschema are checked against.
#include "../../runtime/errors.hpp"
#include "../../runtime/json_schema.hpp"

#include <cstdint>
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

    bool accepts(std::string_view schema_text, nlohmann::json const& value) {
        return json_schema::Schema::parse_literal(schema_text).accepts(value);
    }

    void check_accepts(std::string_view schema_text, nlohmann::json const& value, char const* what) {
        check(accepts(schema_text, value), what);
    }

    void check_rejects(std::string_view schema_text, nlohmann::json const& value, char const* what) {
        check(!accepts(schema_text, value), what);
    }

    template <typename Fn>
    void check_throws(Fn&& fn, char const* what) {
        try {
            fn();
            std::println(stderr, "FAIL: {} (did not throw)", what);
            ++failures;
        } catch (usage_error const&) {
        } catch (...) {
            std::println(stderr, "FAIL: {} (wrong exception type)", what);
            ++failures;
        }
    }

    void test_types_and_objects() {
        std::string_view const schema = R"({
            "type": "object",
            "properties": {
                "name": {"type": "string"},
                "count": {"type": "integer"}
            },
            "required": ["name"],
            "additionalProperties": false
        })";

        check_accepts(schema,
                      {
                        {"name", "x"}
        },
                      "object: required member present");
        check_accepts(schema,
                      {
                        { "name", "x"},
                        {"count",   3}
        },
                      "object: extra declared member");
        check_rejects(schema,
                      {
                        {"count", 3}
        },
                      "object: missing required member");
        check_rejects(schema,
                      {
                        {"name", 3}
        },
                      "object: wrong member type");
        check_rejects(schema,
                      {
                        { "name", "x"},
                        {"other",   1}
        },
                      "object: additionalProperties false");
    }

    void test_arrays_and_bounds() {
        std::string_view const schema = R"({
            "type": "array",
            "items": {"type": "integer", "minimum": 0, "maximum": 10},
            "minItems": 1,
            "maxItems": 2
        })";

        check_accepts(schema, {1}, "array: one item");
        check_accepts(schema, {0, 10}, "array: bounds inclusive");
        check_rejects(schema, {}, "array: below minItems");
        check_rejects(schema, {1, 2, 3}, "array: above maxItems");
        check_rejects(schema, {11}, "array: item above maximum");
        check_rejects(schema, {-1}, "array: item below minimum");
    }

    void test_enum_and_const() {
        check_accepts(R"({"enum": ["a", "b"]})", "a", "enum: allowed value");
        check_rejects(R"({"enum": ["a", "b"]})", "c", "enum: rejected value");
        check_accepts(R"({"const": 42})", 42, "const: equal");
        check_rejects(R"({"const": 42})", 43, "const: not equal");

        // Numeric equality is value-based, not representation-based.
        check_accepts(R"({"enum": [1]})", 1.0, "enum: 1 == 1.0");
        check_accepts(R"({"const": 1})", 1.0, "const: 1 == 1.0");
    }

    void test_uint64_precision() {
        // uint64 max must not be coerced through int64 (which would wrap to -1).
        auto const        max    = std::uint64_t{18'446'744'073'709'551'615ULL};
        std::string const schema = R"({"type": "integer", "minimum": )" + std::to_string(max) + "}";

        check_accepts(schema, nlohmann::json(max), "uint64: max satisfies minimum");
        check_rejects(schema, nlohmann::json(max - 1), "uint64: max-1 is below minimum");

        // int64 min must stay exact too.
        std::string const min_schema = R"({"type": "integer", "maximum": -9223372036854775808})";
        check_accepts(min_schema,
                      nlohmann::json(std::int64_t{-9'223'372'036'854'775'807LL - 1}),
                      "int64: min satisfies maximum");
        check_rejects(min_schema, nlohmann::json(std::int64_t{0}), "int64: zero is above maximum");
    }

    void test_code_point_lengths() {
        // "héllo" is 6 UTF-8 bytes but 5 code points.
        std::string const text = "h\xC3\xA9llo";
        check_accepts(R"({"type": "string", "maxLength": 5})", text, "length: 5 code points");
        check_rejects(R"({"type": "string", "maxLength": 4})", text, "length: not 6 bytes");
        check_accepts(R"({"type": "string", "minLength": 5})", text, "length: minLength code points");
    }

    void test_boolean_schemas() {
        check_accepts("true", nlohmann::json::object(), "boolean schema: true accepts");
        check_rejects("false", nlohmann::json::object(), "boolean schema: false rejects");
    }

    void test_annotations_ignored() {
        check_accepts(R"({"$schema": "https://json-schema.org/draft/2020-12/schema",
                          "title": "x", "description": "y", "default": 1,
                          "type": "integer"})",
                      3,
                      "annotations: ignored");
        // `readOnly`/`writeOnly` are documented annotations and must not be rejected.
        check_accepts(R"({"type": "string", "readOnly": true, "writeOnly": false})",
                      "x",
                      "annotations: readOnly/writeOnly ignored");
    }

    void test_rejected_keywords() {
        for (char const* keyword : {"pattern", "oneOf", "anyOf", "allOf", "$ref", "uniqueItems", "format"}) {
            std::string const schema = std::string(R"({")") + keyword + R"(": {}})";
            check_throws(
              [&] {
                  (void) json_schema::Schema::parse_literal(schema);
              },
              keyword);
        }
        check_throws(
          [] {
              (void) json_schema::Schema::parse_literal(R"({"unknownKeyword": 1})");
          },
          "unknown keyword rejected");
    }

    void test_malformed_schemas() {
        check_throws(
          [] {
              (void) json_schema::Schema::parse_literal("{not json");
          },
          "malformed JSON");
        check_throws(
          [] {
              (void) json_schema::Schema::parse_literal(R"({"type": []})");
          },
          "empty type array");
        check_throws(
          [] {
              (void) json_schema::Schema::parse_literal(R"({"enum": []})");
          },
          "empty enum");
        check_throws(
          [] {
              (void) json_schema::Schema::parse_literal(R"({"type": "wat"})");
          },
          "unknown type");
        check_throws(
          [] {
              (void) json_schema::Schema::parse_literal(R"({"minimum": 5, "maximum": 1})");
          },
          "contradictory numeric bounds");
        check_throws(
          [] {
              (void) json_schema::Schema::parse_literal(R"({"minLength": 5, "maxLength": 1})");
          },
          "contradictory length bounds");
        check_throws(
          [] {
              (void) json_schema::Schema::parse_literal(R"({"additionalProperties": {}})");
          },
          "additionalProperties must be boolean");
    }

} // namespace

int main() {
    test_types_and_objects();
    test_arrays_and_bounds();
    test_enum_and_const();
    test_uint64_precision();
    test_code_point_lengths();
    test_boolean_schemas();
    test_annotations_ignored();
    test_rejected_keywords();
    test_malformed_schemas();

    if (failures != 0) {
        std::println(stderr, "{} check(s) failed", failures);
        return 1;
    }
    std::println("test_json_schema: all checks passed");
    return 0;
}
