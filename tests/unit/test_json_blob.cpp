// `json_blob` and the canonical schema: the subschema is embedded in the
// model-visible schema, internal `x-*` mapping metadata stays out of it, and —
// the important invariant — whatever the canonical schema accepts, `schema::parse`
// also accepts, for every parameter kind.
#include "../../runtime/errors.hpp"
#include "../../runtime/json_schema.hpp"
#include "../../runtime/schema.hpp"
#include "../../runtime/tool_call.hpp"

#include <cstdio>
#include <nlohmann/json.hpp>
#include <print>
#include <string>
#include <string_view>
#include <vector>

using namespace dana;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    void check_contains(std::string_view haystack, std::string_view needle, char const* what) {
        if (!haystack.contains(needle)) {
            std::println(stderr, "FAIL: {} (missing [{:.{}}])", what, needle.data(), static_cast<int>(needle.size()));
            ++failures;
        }
    }

    void check_not_contains(std::string_view haystack, std::string_view needle, char const* what) {
        if (haystack.contains(needle)) {
            std::println(stderr,
                         "FAIL: {} (unexpected [{:.{}}])",
                         what,
                         needle.data(),
                         static_cast<int>(needle.size()));
            ++failures;
        }
    }

    bool parse_accepts(schema::input const& input, nlohmann::json const& value) {
        try {
            (void) schema::parse(input, value);
            return true;
        } catch (usage_error const&) {
            return false;
        }
    }

    bool schema_accepts(schema::input const& input, nlohmann::json const& value) {
        nlohmann::json const tool =
          nlohmann::json::parse(schema::input_to_json("test_tool", "a test tool", input).dump());
        return json_schema::Schema::parse(tool.at("input")).accepts(value);
    }

    schema::input sample_input() {
        return schema::make_input(
          {
            schema::bool_flag("verbose", "be loud"),
            schema::str_flag("name", "a name"),
            schema::int_flag("count", "a count"),
            schema::multi_flag("include", "include a path"),
            schema::enum_flag("mode", "a mode", {"a", "b"}),
            schema::json_blob({
              .name        = "meta",
              .description = "metadata",
              .subschema_json =
                R"({"type":"object","properties":{"k":{"type":"string"}},"required":["k"],"additionalProperties":false})",
              .required = false,
            }),
          },
          {
            schema::argument("FILE", "the file", true, false),
            schema::argument("REST", "extra values", false, true),
          });
    }

    void test_subschema_is_embedded() {
        schema::input const input = sample_input();

        std::string const canonical = schema::input_to_json("t", "d", input).dump();
        check_contains(canonical, R"("meta")", "canonical: json_blob property present");
        check_contains(canonical, R"("required":["k"])", "canonical: subschema required embedded");
        check_contains(canonical, R"("additionalProperties":false)", "canonical: subschema additionalProperties");
        check_not_contains(canonical, "x-flag", "canonical: no internal x-flag");
        check_not_contains(canonical, "x-positional", "canonical: no internal x-positional");

        std::string const internal = schema::to_json_value("t", "d", input).dump();
        check_contains(internal, "x-flag", "internal: x-flag preserved");
        check_contains(internal, "x-positional", "internal: x-positional preserved");
    }

    void test_parse_validates_subschema() {
        schema::input const input = sample_input();

        auto const argv = schema::parse(
          input,
          {
            {"file",      "a.txt"},
            {"meta", {{"k", "v"}}}
        });
        bool saw_flag  = false;
        bool saw_value = false;
        for (std::size_t i = 0; i < argv.size(); ++i) {
            if (argv[i] == "--meta") {
                saw_flag = true;
                if (i + 1 < argv.size()) {
                    saw_value = nlohmann::json::parse(argv[i + 1]) == nlohmann::json{
                                                                        {"k", "v"}
                    };
                }
            }
        }
        check(saw_flag, "parse: json_blob emits its flag");
        check(saw_value, "parse: json_blob emits its JSON value");

        bool threw = false;
        try {
            (void) schema::parse(input,
                                 {
                                   {"file",    "a.txt"},
                                   {"meta", {{"k", 1}}}
            });
        } catch (usage_error const&) {
            threw = true;
        }
        check(threw, "parse: json_blob rejects a value that misses the subschema");
    }

    void test_repeatable_json_blob() {
        schema::input const input                = schema::make_input({
          schema::json_blob({
            .name           = "item",
            .description    = "an item",
            .subschema_json = R"({"type":"object","properties":{"k":{"type":"string"}},"required":["k"]})",
            .required       = false,
          }),
        });
        // Mark it repeatable through the aggregate so the factory stays simple.
        schema::input repeatable                 = input;
        repeatable.parameters.front().repeatable = true;

        auto const argv = schema::parse(
          repeatable,
          {
            {"item", nlohmann::json::array({nlohmann::json{{"k", "a"}}, nlohmann::json{{"k", "b"}}})}
        });
        std::size_t flags = 0;
        for (auto const& token : argv) {
            if (token == "--item") {
                ++flags;
            }
        }
        check(flags == 2, "repeatable json_blob: one flag per item");
    }

    void test_alignment_property() {
        schema::input const input = sample_input();

        std::vector<nlohmann::json> const candidates = {
          {{"file", "a"}},
          {{"file", "a"}, {"verbose", true}},
          {{"file", "a"}, {"verbose", false}},
          {{"file", "a"}, {"name", "x"}},
          {{"file", "a"}, {"name", 3}},
          {{"file", "a"}, {"count", 5}},
          {{"file", "a"}, {"count", 5.5}},
          {{"file", "a"}, {"include", "x"}},
          {{"file", "a"}, {"include", {"x", "y"}}},
          {{"file", "a"}, {"include", nlohmann::json::array()}},
          {{"file", "a"}, {"mode", "a"}},
          {{"file", "a"}, {"mode", "z"}},
          {{"file", "a"}, {"meta", {{"k", "v"}}}},
          {{"file", "a"}, {"meta", {{"k", 1}}}},
          {{"file", "a"}, {"meta", {{"k", "v"}, {"extra", 1}}}},
          {{"file", "a"}, {"meta", nlohmann::json::object()}},
          {{"file", {"a"}}},
          {{"file", nlohmann::json::array()}},
          {{"file", {"a", "b"}}},
          {{"file", "a"}, {"rest", "x"}},
          {{"file", "a"}, {"rest", {"x", "y"}}},
          {{"file", "a"}, {"rest", {1}}},
          {{"file", "a"}, {"verbose", "yes"}},
          {{"file", "a"}, {"unknown", 1}},
          {{"file", "a"},
           {"name", "x"},
           {"count", 1},
           {"include", {"a", "b"}},
           {"mode", "b"},
           {"meta", {{"k", "v"}}},
           {"rest", {"r"}}},
          nlohmann::json::object(),
          nlohmann::json("not an object"),
        };

        for (auto const& candidate : candidates) {
            bool const from_schema = schema_accepts(input, candidate);
            bool const from_parse  = parse_accepts(input, candidate);
            if (from_schema != from_parse) {
                std::println(stderr,
                             "FAIL: alignment: schema={} parse={} for {}",
                             static_cast<int>(from_schema),
                             static_cast<int>(from_parse),
                             candidate.dump());
                ++failures;
            }
        }
    }

} // namespace

int main() {
    test_subschema_is_embedded();
    test_parse_validates_subschema();
    test_repeatable_json_blob();
    test_alignment_property();

    if (failures != 0) {
        std::println(stderr, "{} check(s) failed", failures);
        return 1;
    }
    std::printf("test_json_blob: all checks passed\n");
    return 0;
}
