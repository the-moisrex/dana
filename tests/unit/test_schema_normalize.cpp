// Model-facing JSON Schema normalization: the wire form is canonical without
// changing the accepted value set.

#include "../../runtime/schema_normalize.hpp"

#include <iostream>
#include <nlohmann/json.hpp>
#include <string_view>

namespace {

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    using nlohmann::json;

    void test_flatten_all_of() {
        json schema = {
          {"allOf",
           json::array({
             {{"type", "object"}, {"properties", {{"a", {{"type", "string"}}}}}},
             {{"type", "object"}, {"properties", {{"b", {{"type", "integer"}}}}}},
           })},
        };
        auto const out = dana::schema_normalize::normalize(schema);
        check(!out.contains("allOf"), "allOf: flattened");
        check(out.at("properties").contains("a"), "allOf: keeps first member");
        check(out.at("properties").contains("b"), "allOf: keeps second member");
    }

    void test_all_of_collision_is_kept() {
        json schema = {
          {"allOf",
           json::array({
             {{"type", "object"}, {"properties", {{"a", {{"type", "string"}}}}}},
             {{"type", "object"}, {"properties", {{"a", {{"type", "integer"}}}}}},
           })},
        };
        auto const out = dana::schema_normalize::normalize(schema);
        check(out.contains("allOf"), "allOf: a collision is left untouched");
    }

    void test_inline_defs() {
        json schema = {
          {     "$defs",    {{"X", {{"type", "string"}}}}},
          {      "type",                         "object"},
          {"properties", {{"x", {{"$ref", "#/$defs/X"}}}}},
        };
        auto const out = dana::schema_normalize::normalize(schema);
        check(!out.contains("$defs"), "defs: unused definitions dropped");
        check(out.at("properties").at("x").at("type") == "string", "defs: reference inlined");
    }

    void test_recursive_ref_is_kept() {
        json schema             = json::object();
        schema["$defs"]         = json::object();
        schema["$defs"]["Node"] = {
          {      "type",                               "object"},
          {"properties", {{"next", {{"$ref", "#/$defs/Node"}}}}},
        };
        schema["$ref"] = "#/$defs/Node";
        auto const out = dana::schema_normalize::normalize(schema);
        check(out.contains("$defs"), "recursive: definitions kept");
        check(out.at("properties").at("next").contains("$ref"), "recursive: reference kept");
    }

    void test_safe_integer_bounds() {
        json schema = {
          {      "type",                                                              "object"                        },
          {"properties",
           {{"n", {{"type", "integer"}, {"minimum", -9'007'199'254'740'991LL}, {"maximum", 9'007'199'254'740'991LL}}}}},
        };
        auto const  out = dana::schema_normalize::normalize(schema);
        auto const& n   = out.at("properties").at("n");
        check(!n.contains("minimum"), "integer: safe minimum removed");
        check(!n.contains("maximum"), "integer: safe maximum removed");
    }

    void test_real_bounds_are_kept() {
        json schema = {
          {      "type",                                                         "object"},
          {"properties", {{"n", {{"type", "integer"}, {"minimum", 0}, {"maximum", 100}}}}},
        };
        auto const  out = dana::schema_normalize::normalize(schema);
        auto const& n   = out.at("properties").at("n");
        check(n.at("minimum") == 0 && n.at("maximum") == 100, "integer: real bounds kept");
    }

} // namespace

int main() {
    test_flatten_all_of();
    test_all_of_collision_is_kept();
    test_inline_defs();
    test_recursive_ref_is_kept();
    test_safe_integer_bounds();
    test_real_bounds_are_kept();

    if (failures != 0) {
        std::cerr << failures << " schema normalize test(s) failed\n";
        return 1;
    }
    std::cout << "schema normalize tests passed\n";
    return 0;
}
