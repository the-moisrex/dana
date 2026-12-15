// `flatten_skill_results` merges the three registry arrays for the skill prompt.
// The important invariant: a registry field that is present but `null` (skills.sh
// has no slug, clawhub has no repo, GitHub has no slug or install count) must be
// passed through as `null` instead of throwing a nlohmann `type_error`.
#include "../../toolkit/find_skills.hpp"

#include <cstdio>
#include <nlohmann/json.hpp>
#include <print>
#include <string>
#include <string_view>

using namespace dana;
using nlohmann::json;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    void check_eq(json const& got, json const& want, char const* what) {
        if (got != want) {
            std::println(stderr, "FAIL: {}\n  got:  {}\n  want: {}", what, got.dump(), want.dump());
            ++failures;
        }
    }

    void check_str(std::string_view got, std::string_view want, char const* what) {
        if (got != want) {
            std::println(stderr, "FAIL: {}\n  got:  [{}]\n  want: [{}]", what, got, want);
            ++failures;
        }
    }

    // Mirrors what `find_skills` emits: every row carries the full field set, and
    // the fields a board does not have are literal nulls.
    json sample_document() {
        return {
          {"skills_sh",
           json::array({
           {
           {"board", "skills.sh"},
           {"name", "alpha"},
           {"summary", nullptr},
           {"installs", 42},
           {"stars", nullptr},
           {"url", "https://www.skills.sh/o/r/alpha"},
           {"repo", "o/r"},
           {"slug", nullptr},
           {"match", 100},
           },
           })},
          {  "clawhub",
           json::array({
           {
           {"board", "clawhub"},
           {"name", "beta"},
           {"summary", "b"},
           {"installs", 7},
           {"stars", 3},
           {"url", "https://clawhub.ai/skill/beta"},
           {"repo", nullptr},
           {"slug", "beta"},
           {"match", 50},
           },
           })},
          {   "github",
           json::array({
           {
           {"board", "github"},
           {"name", "o/gamma"},
           {"summary", nullptr},
           {"stars", 9},
           {"url", "https://github.com/o/gamma"},
           {"repo", "o/gamma"},
           {"match", 10},
           },
           })},
        };
    }

    void test_null_fields_are_preserved() {
        json const out = toolkit::flatten_skill_results(sample_document());

        check(out.is_array() && out.size() == 3, "one flattened record per registry row");
        if (!out.is_array() || out.size() != 3) {
            return;
        }

        check_eq(out[0]["idx"], 1, "skills.sh idx starts at 1");
        check_eq(out[1]["idx"], 2, "clawhub idx continues the sequence");
        check_eq(out[2]["idx"], 3, "github idx continues the sequence");

        check_str(out[0]["name"].get<std::string>(), "alpha", "skills.sh name");
        check_str(out[0]["board"].get<std::string>(), "skills.sh", "skills.sh board");
        check_str(out[0]["url"].get<std::string>(), "https://www.skills.sh/o/r/alpha", "skills.sh url");
        check_str(out[0]["repo"].get<std::string>(), "o/r", "skills.sh repo is a string");
        check(out[0]["slug"].is_null(), "skills.sh null slug stays null");
        check_eq(out[0]["installs"], 42, "skills.sh installs is a number");
        check(out[0]["stars"].is_null(), "skills.sh null stars stays null");
        check_eq(out[0]["match"], 100, "skills.sh match is copied");

        check_str(out[1]["name"].get<std::string>(), "beta", "clawhub name");
        check(out[1]["repo"].is_null(), "clawhub null repo stays null");
        check_str(out[1]["slug"].get<std::string>(), "beta", "clawhub slug is a string");
        check_eq(out[1]["installs"], 7, "clawhub installs is a number");
        check_eq(out[1]["stars"], 3, "clawhub stars is a number");

        check_str(out[2]["name"].get<std::string>(), "o/gamma", "github name");
        check(out[2]["slug"].is_null(), "github has no slug");
        check(out[2]["installs"].is_null(), "github has no install count");
        check_eq(out[2]["stars"], 9, "github stars is a number");
    }

    void test_missing_and_malformed_input() {
        check(toolkit::flatten_skill_results(json::object()).empty(), "an empty document flattens to nothing");
        check(toolkit::flatten_skill_results(json(nullptr)).empty(), "null input flattens to nothing");
        check(toolkit::flatten_skill_results(json::array()).empty(), "array input flattens to nothing");

        json const partial = {
          {"skills_sh",  json::array()},
          {  "clawhub",        nullptr},
          {   "github", json::object()},
        };
        check(toolkit::flatten_skill_results(partial).empty(), "missing or non-array boards are skipped");

        json const sparse = {
          {"skills_sh", json::array({json::object()})}
        };
        json const out = toolkit::flatten_skill_results(sparse);
        check(out.is_array() && out.size() == 1, "a sparse row still flattens");
        if (out.is_array() && out.size() == 1) {
            check_str(out[0]["name"].get<std::string>(), "", "missing name becomes an empty string");
            check_str(out[0]["board"].get<std::string>(), "", "missing board becomes an empty string");
            check(out[0]["repo"].is_null(), "missing repo stays null");
            check(out[0]["slug"].is_null(), "missing slug stays null");
            check(out[0]["installs"].is_null(), "missing installs stays null");
            check_eq(out[0]["match"], 0, "missing match becomes 0");
        }
    }

} // namespace

int main() {
    test_null_fields_are_preserved();
    test_missing_and_malformed_input();

    if (failures != 0) {
        std::println(stderr, "{} check(s) failed", failures);
        return 1;
    }
    std::printf("test_find_skills: all checks passed\n");
    return 0;
}
