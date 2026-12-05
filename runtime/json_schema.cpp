#include "json_schema.hpp"

#include "errors.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace dana::json_schema {

    namespace {

        constexpr std::array<std::string_view, 7> kTypes = {
          "object",
          "array",
          "string",
          "number",
          "integer",
          "boolean",
          "null",
        };

        constexpr std::array<std::string_view, 13> kSupported = {
          "type",
          "properties",
          "required",
          "items",
          "enum",
          "const",
          "minimum",
          "maximum",
          "minLength",
          "maxLength",
          "minItems",
          "maxItems",
          "additionalProperties",
        };

        constexpr std::array<std::string_view, 10> kAnnotations = {
          "$schema",
          "$id",
          "$comment",
          "title",
          "description",
          "default",
          "examples",
          "deprecated",
          "readOnly",
          "writeOnly",
        };

        // Recognised but unsupported: name them so the error is actionable.
        constexpr std::array<std::string_view, 25> kRejected = {
          "uniqueItems",
          "pattern",
          "$ref",
          "oneOf",
          "anyOf",
          "allOf",
          "not",
          "if",
          "then",
          "else",
          "multipleOf",
          "exclusiveMinimum",
          "exclusiveMaximum",
          "patternProperties",
          "minProperties",
          "maxProperties",
          "prefixItems",
          "contains",
          "minContains",
          "maxContains",
          "format",
          "contentEncoding",
          "contentMediaType",
          "$defs",
          "unevaluatedProperties",
        };

        template <std::size_t Extent>
        bool has_name(std::array<std::string_view, Extent> const& names, std::string_view key) {
            return std::ranges::any_of(names, [key](std::string_view name) {
                return name == key;
            });
        }

        bool is_type_name(std::string_view name) {
            return has_name(kTypes, name);
        }

        bool is_supported(std::string_view key) {
            return has_name(kSupported, key);
        }

        bool is_annotation(std::string_view key) {
            return has_name(kAnnotations, key);
        }

        bool is_rejected(std::string_view key) {
            return has_name(kRejected, key);
        }

        bool matches_type(std::string_view type, nlohmann::json const& value) {
            if (type == "object") {
                return value.is_object();
            }
            if (type == "array") {
                return value.is_array();
            }
            if (type == "string") {
                return value.is_string();
            }
            if (type == "number") {
                return value.is_number();
            }
            if (type == "integer") {
                return value.is_number_integer(); // covers signed and unsigned
            }
            if (type == "boolean") {
                return value.is_boolean();
            }
            if (type == "null") {
                return value.is_null();
            }
            return false;
        }

        // Exact comparison of two JSON numbers. Integral values compare without
        // ever casting a uint64 through int64; mixed values compare as long double.
        // long double is the widest exact integer representation available; a
        // double would lose uint64 precision.
        // NOLINTBEGIN(google-runtime-float)
        int compare_numbers(nlohmann::json const& lhs, nlohmann::json const& rhs) {
            bool const lhs_int = lhs.is_number_integer();
            bool const rhs_int = rhs.is_number_integer();
            bool const lhs_uns = lhs.is_number_unsigned();
            bool const rhs_uns = rhs.is_number_unsigned();

            if (lhs_int && rhs_int) {
                if (!lhs_uns && !rhs_uns) {
                    std::int64_t const left  = lhs.get<std::int64_t>();
                    std::int64_t const right = rhs.get<std::int64_t>();
                    if (left < right) {
                        return -1;
                    }
                    return left > right ? 1 : 0;
                }
                if (lhs_uns && rhs_uns) {
                    std::uint64_t const left  = lhs.get<std::uint64_t>();
                    std::uint64_t const right = rhs.get<std::uint64_t>();
                    if (left < right) {
                        return -1;
                    }
                    return left > right ? 1 : 0;
                }
                if (!lhs_uns && rhs_uns) {
                    std::int64_t const left = lhs.get<std::int64_t>();
                    if (left < 0) {
                        return -1;
                    }
                    auto const right         = rhs.get<std::uint64_t>();
                    auto const left_unsigned = static_cast<std::uint64_t>(left);
                    if (left_unsigned < right) {
                        return -1;
                    }
                    return left_unsigned > right ? 1 : 0;
                }
                std::int64_t const right = rhs.get<std::int64_t>();
                if (right < 0) {
                    return 1;
                }
                auto const left           = lhs.get<std::uint64_t>();
                auto const right_unsigned = static_cast<std::uint64_t>(right);
                if (left < right_unsigned) {
                    return -1;
                }
                return left > right_unsigned ? 1 : 0;
            }

            auto const to_long_double = [](nlohmann::json const& value) -> long double {
                if (value.is_number_float()) {
                    return static_cast<long double>(value.get<double>());
                }
                if (value.is_number_unsigned()) {
                    return static_cast<long double>(value.get<std::uint64_t>());
                }
                return static_cast<long double>(value.get<std::int64_t>());
            };
            long double const left  = to_long_double(lhs);
            long double const right = to_long_double(rhs);
            if (left < right) {
                return -1;
            }
            return left > right ? 1 : 0;
        }

        // NOLINTEND(google-runtime-float)

        bool json_equal(nlohmann::json const& lhs, nlohmann::json const& rhs) {
            if (lhs.is_number() && rhs.is_number()) {
                return compare_numbers(lhs, rhs) == 0;
            }
            return lhs == rhs;
        }

        // Count Unicode code points, not UTF-8 bytes: a continuation byte
        // (10xxxxxx) is not the start of a character.
        std::size_t utf8_length(std::string_view text) {
            constexpr unsigned char continuation_mask = 0xC0U;
            constexpr unsigned char continuation_bits = 0x80U;
            std::size_t             count             = 0;
            for (char const code_unit : text) {
                if ((static_cast<unsigned char>(code_unit) & continuation_mask) != continuation_bits) {
                    ++count;
                }
            }
            return count;
        }

        bool non_negative_integer(nlohmann::json const& value) {
            if (value.is_number_unsigned()) {
                return true;
            }
            if (value.is_number_integer()) {
                return value.get<std::int64_t>() >= 0;
            }
            return false;
        }

        std::uint64_t as_uint(nlohmann::json const& value) {
            if (value.is_number_unsigned()) {
                return value.get<std::uint64_t>();
            }
            return static_cast<std::uint64_t>(value.get<std::int64_t>());
        }

        // NOLINTNEXTLINE(misc-no-recursion) — a schema is a tree; depth is bounded above.
        void validate_schema(nlohmann::json const& node, int depth) {
            if (depth > max_depth) {
                throw usage_error{std::format("json schema: nested deeper than {}\n", max_depth)};
            }
            if (node.is_boolean()) {
                return;
            }
            if (!node.is_object()) {
                throw usage_error{"json schema: a schema must be an object or a boolean\n"};
            }

            for (auto const& [key, value] : node.items()) {
                if (is_annotation(key)) {
                    if (key == "$schema") {
                        if (!value.is_string()) {
                            throw usage_error{"json schema: $schema must be a string\n"};
                        }
                        std::string const schema_id = value.get<std::string>();
                        if (schema_id != "http://json-schema.org/draft-07/schema#" &&
                            schema_id != "http://json-schema.org/draft-07/schema" &&
                            schema_id != "https://json-schema.org/draft/2020-12/schema")
                        {
                            throw usage_error{std::format("json schema: unsupported $schema '{}'\n", schema_id)};
                        }
                    }
                    continue;
                }
                if (!is_supported(key)) {
                    throw usage_error{
                      std::format("json schema: {} keyword '{}'\n", is_rejected(key) ? "unsupported" : "unknown", key)};
                }

                if (key == "type") {
                    auto const check_type = [](nlohmann::json const& name) {
                        if (!name.is_string() || !is_type_name(name.get<std::string>())) {
                            throw usage_error{"json schema: 'type' must name a supported type\n"};
                        }
                    };
                    if (value.is_string()) {
                        check_type(value);
                    } else if (value.is_array()) {
                        if (value.empty()) {
                            throw usage_error{"json schema: 'type' array must not be empty\n"};
                        }
                        for (auto const& name : value) {
                            check_type(name);
                        }
                    } else {
                        throw usage_error{"json schema: 'type' must be a string or an array of strings\n"};
                    }
                } else if (key == "properties") {
                    if (!value.is_object()) {
                        throw usage_error{"json schema: 'properties' must be an object\n"};
                    }
                    for (auto const& [name, subschema] : value.items()) {
                        (void) name;
                        validate_schema(subschema, depth + 1);
                    }
                } else if (key == "required") {
                    if (!value.is_array()) {
                        throw usage_error{"json schema: 'required' must be an array of strings\n"};
                    }
                    for (auto const& name : value) {
                        if (!name.is_string()) {
                            throw usage_error{"json schema: 'required' must be an array of strings\n"};
                        }
                    }
                } else if (key == "items") {
                    validate_schema(value, depth + 1);
                } else if (key == "enum") {
                    if (!value.is_array() || value.empty()) {
                        throw usage_error{"json schema: 'enum' must be a non-empty array\n"};
                    }
                } else if (key == "const") {
                    // Any JSON value is a valid const.
                } else if (key == "minimum" || key == "maximum") {
                    if (!value.is_number()) {
                        throw usage_error{std::format("json schema: '{}' must be a number\n", key)};
                    }
                } else if (key == "minLength" || key == "maxLength" || key == "minItems" || key == "maxItems") {
                    if (!non_negative_integer(value)) {
                        throw usage_error{std::format("json schema: '{}' must be a non-negative integer\n", key)};
                    }
                } else if (key == "additionalProperties" && !value.is_boolean()) {
                    throw usage_error{"json schema: 'additionalProperties' must be a boolean\n"};
                }
            }

            if (node.contains("minimum") && node.contains("maximum") &&
                compare_numbers(node.at("minimum"), node.at("maximum")) > 0)
            {
                throw usage_error{"json schema: 'minimum' is greater than 'maximum'\n"};
            }
            if (node.contains("minLength") && node.contains("maxLength") &&
                compare_numbers(node.at("minLength"), node.at("maxLength")) > 0)
            {
                throw usage_error{"json schema: 'minLength' is greater than 'maxLength'\n"};
            }
            if (node.contains("minItems") && node.contains("maxItems") &&
                compare_numbers(node.at("minItems"), node.at("maxItems")) > 0)
            {
                throw usage_error{"json schema: 'minItems' is greater than 'maxItems'\n"};
            }
        }

        [[noreturn]] void fail(std::string const& path, std::string_view message) {
            throw usage_error{std::format("json schema: {}{}\n", path.empty() ? "$" : path, message)};
        }

        // NOLINTBEGIN(misc-no-recursion) — a value is a tree; depth is bounded above.
        void
        validate_value(nlohmann::json const& schema, nlohmann::json const& value, std::string const& path, int depth) {
            if (depth > max_depth) {
                fail(path, ": nested deeper than the schema limit");
            }
            if (schema.is_boolean()) {
                if (!schema.get<bool>()) {
                    fail(path, ": rejected by a false schema");
                }
                return;
            }

            if (schema.contains("type")) {
                auto const& type    = schema.at("type");
                bool        matched = false;
                if (type.is_string()) {
                    matched = matches_type(type.get<std::string>(), value);
                } else {
                    for (auto const& name : type) {
                        if (matches_type(name.get<std::string>(), value)) {
                            matched = true;
                            break;
                        }
                    }
                }
                if (!matched) {
                    fail(path, std::format(": expected type {}", type.dump()));
                }
            }

            if (schema.contains("enum")) {
                bool matched = false;
                for (auto const& candidate : schema.at("enum")) {
                    if (json_equal(value, candidate)) {
                        matched = true;
                        break;
                    }
                }
                if (!matched) {
                    fail(path, ": value is not one of the allowed values");
                }
            }

            if (schema.contains("const") && !json_equal(value, schema.at("const"))) {
                fail(path, ": value does not equal const");
            }

            if (value.is_object()) {
                if (schema.contains("required")) {
                    for (auto const& name : schema.at("required")) {
                        if (!value.contains(name.get<std::string>())) {
                            fail(path, std::format(": missing required '{}'", name.get<std::string>()));
                        }
                    }
                }
                auto const properties =
                  schema.contains("properties") ? schema.at("properties") : nlohmann::json::object();
                for (auto const& [name, subschema] : properties.items()) {
                    if (value.contains(name)) {
                        validate_value(subschema, value.at(name), std::format("{}.{}", path, name), depth + 1);
                    }
                }
                if (schema.contains("additionalProperties") && schema.at("additionalProperties").is_boolean() &&
                    !schema.at("additionalProperties").get<bool>())
                {
                    for (auto const& [name, unused] : value.items()) {
                        (void) unused;
                        if (!properties.contains(name)) {
                            fail(path, std::format(": unexpected property '{}'", name));
                        }
                    }
                }
            }

            if (value.is_array()) {
                if (schema.contains("items")) {
                    for (std::size_t index = 0; index < value.size(); ++index) {
                        validate_value(schema.at("items"),
                                       value.at(index),
                                       std::format("{}[{}]", path, index),
                                       depth + 1);
                    }
                }
                if (schema.contains("minItems") && value.size() < as_uint(schema.at("minItems"))) {
                    fail(path, ": fewer items than minItems");
                }
                if (schema.contains("maxItems") && value.size() > as_uint(schema.at("maxItems"))) {
                    fail(path, ": more items than maxItems");
                }
            }

            if (value.is_string()) {
                std::size_t const length = utf8_length(value.get<std::string>());
                if (schema.contains("minLength") && length < as_uint(schema.at("minLength"))) {
                    fail(path, ": shorter than minLength");
                }
                if (schema.contains("maxLength") && length > as_uint(schema.at("maxLength"))) {
                    fail(path, ": longer than maxLength");
                }
            }

            if (value.is_number()) {
                if (schema.contains("minimum") && compare_numbers(value, schema.at("minimum")) < 0) {
                    fail(path, ": less than minimum");
                }
                if (schema.contains("maximum") && compare_numbers(value, schema.at("maximum")) > 0) {
                    fail(path, ": greater than maximum");
                }
            }
        }

        // NOLINTEND(misc-no-recursion)

    } // namespace

    Schema Schema::parse(nlohmann::json value) {
        Schema schema;
        schema.schema_ = std::move(value);
        validate_schema(schema.schema_, 0);
        return schema;
    }

    Schema Schema::parse_literal(std::string_view text) {
        if (text.size() > max_schema_bytes) {
            throw usage_error{std::format("json schema: larger than {} bytes\n", max_schema_bytes)};
        }
        nlohmann::json parsed;
        try {
            parsed = nlohmann::json::parse(text);
        } catch (nlohmann::json::parse_error const& err) {
            throw usage_error{std::format("json schema: invalid JSON: {}\n", err.what())};
        }
        return parse(std::move(parsed));
    }

    void Schema::validate(nlohmann::json const& value) const {
        validate_value(schema_, value, {}, 0);
    }

    bool Schema::accepts(nlohmann::json const& value) const noexcept {
        try {
            validate(value);
            return true;
        } catch (...) {
            return false;
        }
    }

} // namespace dana::json_schema
