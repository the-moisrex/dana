// The native tool-call accumulator: OpenAI-compatible streams fragment calls
// across deltas (and may interleave several by index), so the adapter must
// reassemble them exactly and refuse anything it cannot parse. These are the
// recorded stream shapes Phase 2 must accept or reject.
#include "../../ai/providers/tool_accumulator.hpp"

#include <cstdio>
#include <nlohmann/json.hpp>
#include <print>
#include <stdexcept>
#include <string>
#include <tuple>

using namespace dana::ai;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    nlohmann::json parse(char const* text) {
        return nlohmann::json::parse(text);
    }

    void test_single_call_in_fragments() {
        tool_call_accumulator accumulator;
        check(accumulator.feed(
                parse(R"([{"index":0,"id":"call_a","type":"function","function":{"name":"read","arguments":""}}])")),
              "single: first fragment accepted");
        check(accumulator.feed(parse(R"([{"index":0,"function":{"arguments":"{\"file\":"}}])")),
              "single: argument fragment accepted");
        check(accumulator.feed(parse(R"([{"index":0,"function":{"arguments":"\"a.txt\"}"}}])")),
              "single: closing fragment accepted");

        auto const calls = accumulator.finish();
        check(calls.size() == 1, "single: one call");
        check(calls[0].id == "call_a", "single: id");
        check(calls[0].name == "read", "single: name");
        check(calls[0].arguments == parse(R"({"file":"a.txt"})"), "single: assembled arguments");
    }

    void test_multiple_and_interleaved() {
        tool_call_accumulator accumulator;
        // Two calls open in the same chunk, then their arguments interleave.
        check(accumulator.feed(parse(
                R"([{"index":0,"id":"call_a","function":{"name":"read","arguments":"{\"file\":"}},)"
                R"({"index":1,"id":"call_b","function":{"name":"glob","arguments":"{\"pattern\":"}}])")),
              "interleaved: opening chunk accepted");
        check(accumulator.feed(parse(R"([{"index":1,"function":{"arguments":"\"*.cpp\"}"}},)"
                                     R"({"index":0,"function":{"arguments":"\"b.txt\"}"}}])")),
              "interleaved: closing chunk accepted");

        auto const calls = accumulator.finish();
        check(calls.size() == 2, "interleaved: two calls");
        check(calls[0].name == "read" && calls[0].arguments == parse(R"({"file":"b.txt"})"), "interleaved: first call");
        check(calls[1].name == "glob" && calls[1].arguments == parse(R"({"pattern":"*.cpp"})"),
              "interleaved: second call");
    }

    void test_empty_arguments_mean_object() {
        tool_call_accumulator accumulator;
        check(accumulator.feed(parse(R"([{"index":0,"id":"c","function":{"name":"glob"}}])")), "empty args: accepted");
        auto const calls = accumulator.finish();
        check(calls.size() == 1 && calls[0].arguments == nlohmann::json::object(), "empty args: parsed as {}");
    }

    void test_malformed_arguments_are_rejected() {
        tool_call_accumulator accumulator;
        check(accumulator.feed(parse(R"([{"index":0,"id":"c","function":{"name":"read","arguments":"{not json"}}])")),
              "malformed: fed");
        bool threw = false;
        try {
            std::ignore = accumulator.finish();
        } catch (std::runtime_error const&) {
            threw = true;
        }
        check(threw, "malformed: finish throws");
    }

    void test_missing_name_is_rejected() {
        tool_call_accumulator accumulator;
        check(accumulator.feed(parse(R"([{"index":0,"id":"c","function":{"arguments":"{}"}}])")), "no name: fed");
        bool threw = false;
        try {
            std::ignore = accumulator.finish();
        } catch (std::runtime_error const&) {
            threw = true;
        }
        check(threw, "no name: finish throws");
    }

    void test_non_object_arguments_are_rejected() {
        tool_call_accumulator accumulator;
        check(accumulator.feed(parse(R"([{"index":0,"id":"c","function":{"name":"read","arguments":"[1,2]"}}])")),
              "array args: fed");
        bool threw = false;
        try {
            std::ignore = accumulator.finish();
        } catch (std::runtime_error const&) {
            threw = true;
        }
        check(threw, "array args: finish throws");
    }

    void test_garbage_entry_is_rejected() {
        tool_call_accumulator accumulator;
        check(!accumulator.feed(parse(R"([{"index":0,"id":"c"}])")), "no function: feed returns false");
        check(!accumulator.feed(nlohmann::json::object()), "non-array: feed returns false");
        check(accumulator.empty(), "rejected entries are not accumulated");
    }

} // namespace

int main() {
    test_single_call_in_fragments();
    test_multiple_and_interleaved();
    test_empty_arguments_mean_object();
    test_malformed_arguments_are_rejected();
    test_missing_name_is_rejected();
    test_non_object_arguments_are_rejected();
    test_garbage_entry_is_rejected();

    if (failures != 0) {
        std::println(stderr, "{} check(s) failed", failures);
        return 1;
    }
    std::println("test_tool_accumulator: all checks passed");
    return 0;
}
