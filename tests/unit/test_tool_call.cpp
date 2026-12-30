// The tool-call layer: `schema::parse` (the execution contract) and
// `tool_call::extract` (finding calls in an AI answer). The end-to-end sink is
// covered by the ctest smokes in tests/CMakeLists.txt.
#include "../../runtime/errors.hpp"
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

    void check_equal(std::string const& actual, std::string const& expected, char const* what) {
        if (actual != expected) {
            std::println(stderr, "FAIL: {} (got '{}', want '{}')", what, actual, expected);
            ++failures;
        }
    }

    // A tool shaped like `.grep`: a boolean, a repeatable value flag, an integer
    // and two operands (one required, one optional).
    schema::input grep_like() {
        return schema::make_input(
          {
            schema::bool_flag("ignore-case", "Case-insensitive", "i"),
            schema::multi_flag("include", "Only these globs", "GLOB"),
            schema::int_flag("head", "Keep N lines"),
            schema::enum_flag("mode", "Mode", {"fast", "slow"}),
          },
          {
            schema::argument("PATTERN", "The pattern", true),
            schema::argument("PATH", "Where", false),
          });
    }

    void test_parse() {
        schema::input const tool = grep_like();

        auto const argv = schema::parse(
          tool,
          nlohmann::json{
            {    "pattern",             "TODO"},
            {       "path",              "src"},
            {"ignore-case",               true},
            {    "include", {"*.cpp", "*.hpp"}},
            {       "head",                 10},
            {       "mode",             "fast"},
        });
        std::vector<std::string> const expected = {
          "--ignore-case",
          "--include",
          "*.cpp",
          "--include",
          "*.hpp",
          "--head",
          "10",
          "--mode",
          "fast",
          "TODO",
          "src",
        };
        check(argv == expected, "parse turns JSON into flags then operands");

        // A false boolean is omitted; an optional operand may be absent.
        auto const minimal = schema::parse(
          tool,
          nlohmann::json{
            {    "pattern",   "x"},
            {"ignore-case", false},
        });
        check(minimal == std::vector<std::string>{"x"}, "parse omits false flags and optional operands");

        // Missing required operand.
        bool threw = false;
        try {
            (void) schema::parse(tool,
                                 nlohmann::json{
                                   {"path", "src"},
            });
        } catch (usage_error const&) {
            threw = true;
        }
        check(threw, "parse rejects a missing required operand");

        // Unknown key.
        threw = false;
        try {
            (void) schema::parse(
              tool,
              nlohmann::json{
                {"pattern", "x"},
                {   "nope",   1},
            });
        } catch (usage_error const&) {
            threw = true;
        }
        check(threw, "parse rejects an unknown key");

        // Wrong type.
        threw = false;
        try {
            (void) schema::parse(
              tool,
              nlohmann::json{
                {"pattern",   "x"},
                {   "head", "ten"},
            });
        } catch (usage_error const&) {
            threw = true;
        }
        check(threw, "parse rejects a wrong type");

        // Bad enum value.
        threw = false;
        try {
            (void) schema::parse(
              tool,
              nlohmann::json{
                {"pattern",      "x"},
                {   "mode", "medium"},
            });
        } catch (usage_error const&) {
            threw = true;
        }
        check(threw, "parse rejects a bad enum value");

        // A repeatable flag given a scalar is accepted as one occurrence.
        auto const scalar_repeat = schema::parse(
          tool,
          nlohmann::json{
            {"pattern",     "x"},
            {"include", "*.cpp"},
        });
        check(scalar_repeat == std::vector<std::string>{"--include", "*.cpp", "x"},
              "parse accepts a scalar for a repeatable flag");

        // An input alias maps to the parameter's own flag spelling.
        schema::input const aliased = schema::make_input({
          schema::with_input_alias(schema::int_flag("head", "Keep N lines"), "limit"),
        });
        check(schema::parse(aliased,
                            nlohmann::json{
                              {"limit", 5},
        }) == std::vector<std::string>{"--head", "5"},
              "parse accepts a declared input alias");
    }

    void test_parse_shapes() {
        schema::input const tool = schema::make_input(
          {
            schema::multi_flag("include", "Globs", "GLOB"),
          },
          {
            schema::argument("FILE", "Files", true, true),
          });

        // A variadic operand accepts both a scalar and an array.
        check(schema::parse(tool,
                            nlohmann::json{
                              {"file", "a.cpp"},
        }) == std::vector<std::string>{"a.cpp"},
              "parse accepts a scalar for a variadic operand");
        check(schema::parse(tool,
                            nlohmann::json{
                              {"file", {"a.cpp", "b.cpp"}},
        }) == std::vector<std::string>{"a.cpp", "b.cpp"},
              "parse accepts an array for a variadic operand");

        // A non-variadic operand accepts a one-element array.
        schema::input const single = schema::make_input({}, {schema::argument("PATTERN", "Pattern", true)});
        check(schema::parse(single,
                            nlohmann::json{
                              {"pattern", {"*.cpp"}},
        }) == std::vector<std::string>{"*.cpp"},
              "parse accepts a one-element array for a scalar operand");
    }

    void test_extract() {
        // One fenced json block among prose.
        auto const one = tool_call::extract(R"(Here you go:
```json
{"tool": "glob", "input": {"pattern": "*.cpp"}}
```
)");
        check(one.size() == 1, "extract finds one fenced call");
        check(one[0].name == "glob", "extract keeps the tool name");
        check(one[0].input["pattern"] == "*.cpp", "extract keeps the input");

        // Several blocks, plus a non-call block that must be ignored.
        auto const many = tool_call::extract(R"(
```json
{"tool": "glob", "input": {"pattern": "*.cpp"}}
```
```json
{"not_a_tool": true}
```
```json
[{"tool": "read", "input": {"file": "a.cpp"}}, {"tool": "grep", "input": {"pattern": "x"}}]
```
)");
        check(many.size() == 3, "extract reads every call and skips non-calls");
        check(many[1].name == "read" && many[2].name == "grep", "extract reads a top-level array of calls");

        // A bare JSON document.
        auto const bare = tool_call::extract(R"({"tool": "read", "input": {"file": "a.cpp"}})");
        check(bare.size() == 1 && bare[0].name == "read", "extract accepts a bare JSON document");

        // Several bare calls separated by prose/newlines, with a fabricated
        // result object between them. A planner sometimes writes this instead of
        // fencing each call; every call must still be found.
        auto const bare_many = tool_call::extract(R"(
{"tool": "read", "file": "a.cpp"}
Here is the file:
{"file": "a.cpp", "content": "int main() { return 0; }"}
{"tool": "edit", "path": "a.cpp", "line": 3, "new": "x"}
{"tool": "edit", "path": "a.cpp", "line": 9, "new": "y"}
)");
        check(bare_many.size() == 3, "extract finds every bare call in prose");
        check(bare_many[0].name == "read" && bare_many[1].name == "edit" && bare_many[2].name == "edit",
              "extract keeps the bare call order");
        check(bare_many[1].input["line"] == 3 && bare_many[2].input["line"] == 9,
              "extract keeps each bare call's own input");

        // A planner can repeat the same call in one answer; the harness runs it
        // once so the result is not fed back five times.
        auto const deduped = tool_call::extract(R"(
{"tool": "read", "file": "a.cpp"}
{"tool": "read", "file": "a.cpp"}
{"tool": "read", "file": "b.cpp"}
)");
        check(deduped.size() == 2, "extract drops an identical repeated call");
        check(deduped[0].input["file"] == "a.cpp" && deduped[1].input["file"] == "b.cpp",
              "extract keeps the first occurrence and the distinct call");

        // Plain prose has no calls.
        check(tool_call::extract("just an answer").empty(), "extract ignores prose");

        // Flat shape: parameters beside `tool`.
        auto const flat = tool_call::extract(R"({"tool": "cli", "command": "cat a.cpp"})");
        check(flat.size() == 1 && flat[0].input["command"] == "cat a.cpp", "extract reads the flat call shape");

        // OpenAI-style `arguments`.
        auto const args = tool_call::extract(R"({"tool": "cli", "arguments": {"command": "ls"}})");
        check(args.size() == 1 && args[0].input["command"] == "ls", "extract reads an `arguments` object");

        // A string-encoded input object.
        auto const encoded = tool_call::extract(R"({"tool": "read", "input": "{\"file\": \"a.cpp\"}"})");
        check(encoded.size() == 1 && encoded[0].input["file"] == "a.cpp", "extract decodes a string input");

        // Code inside a JSON string is often escaped as C/C++ (`\v` is not a
        // JSON escape). The call must still be found, with the backslash kept.
        auto const escaped = tool_call::extract(R"({"tool": "edit", "input": {"path": "a.cpp", "new": "U'\v'"}})");
        check(escaped.size() == 1, "extract repairs invalid JSON escapes");
        check(escaped[0].input["new"] == "U'\\v'", "extract keeps the backslash of an invalid escape");
    }

    void test_dsml() {
        // DeepSeek V4.1: DSML markup with the `｜126｜` token and a space
        // before the tag name. `string="true"` is raw text, `string="false"` is JSON.
        auto const dsml = tool_call::extract(R"DSML(<｜126｜ calls>
<｜126｜ invoke name="cli">
<｜126｜ parameter name="command" string="false">["git", "status", "--short"]</｜126｜ parameter>
</｜126｜ invoke>
<｜126｜ invoke name="grep">
<｜126｜ parameter name="pattern" string="true">TODO</｜126｜ parameter>
<｜126｜ parameter name="head" string="false">40</｜126｜ parameter>
</｜126｜ invoke>
</｜126｜ calls>)DSML");
        check(dsml.size() == 2, "dsml finds every invoke");
        check(dsml[0].name == "cli", "dsml keeps the tool name");
        check(dsml[0].input["command"].is_array() && dsml[0].input["command"][0] == "git",
              "dsml decodes a JSON array parameter");
        check(dsml[1].input["pattern"] == "TODO", "dsml keeps a raw string parameter");
        check(dsml[1].input["head"] == 40, "dsml decodes a JSON number parameter");

        // The bare `126` token (no fullwidth bars) and no space after it.
        auto const bare_token = tool_call::extract(R"DSML(<126tool_calls>
<126invoke name="glob">
<126parameter name="pattern" string="true">*.cpp</126parameter>
</126invoke>
</126calls>)DSML");
        check(bare_token.size() == 1 && bare_token[0].name == "glob", "dsml accepts the bare token");
        check(bare_token[0].input["pattern"] == "*.cpp", "dsml reads the bare-token parameter");

        // The fused `name="x": value}` shape a model occasionally emits.
        auto const fused = tool_call::extract(R"DSML(<｜126｜ calls>
<｜126｜ invoke name="cli">
<｜126｜ parameter name="command": ["git", "log", "--oneline", "-5"]}</｜126｜ parameter>
</｜126｜ invoke>
</｜126｜ calls>)DSML");
        check(fused.size() == 1, "dsml reads the fused parameter shape");
        check(fused[0].input["command"].is_array() && fused[0].input["command"][0] == "git",
              "dsml repairs the fused value");

        // A no-argument call inside a `<calls>` wrapper is still a call even
        // though it carries no `<parameter>` tag.
        auto const no_args = tool_call::extract(R"DSML(<｜126｜ calls>
<｜126｜ invoke name="some_tool">
</｜126｜ invoke>
</｜126｜ calls>)DSML");
        check(no_args.size() == 1 && no_args[0].name == "some_tool",
              "dsml accepts a no-argument invoke inside a calls wrapper");

        // An Anthropic-style invoke with no wrapper token.
        auto const plain = tool_call::extract(
          R"DSML(<invoke name="read"><parameter name="file" string="true">a.cpp</parameter></invoke>)DSML");
        check(plain.size() == 1 && plain[0].input["file"] == "a.cpp", "dsml reads an unwrapped invoke");

        // Prose that merely mentions an unclosed tag is not a call.
        check(tool_call::extract("use <invoke name=\"read\"> to read").empty(), "dsml ignores unclosed prose");
    }

    void test_ids() {
        // Text calls have no provider id, so `extract` assigns a deterministic
        // one. Both transports then carry the same `call` shape.
        auto const calls =
          tool_call::extract(R"({"calls": [{"tool": "read", "file": "a.cpp"}, {"tool": "read", "file": "b.cpp"}]})");
        check(calls.size() == 2, "ids: two calls");
        check(calls[0].id == "call_0" && calls[1].id == "call_1", "ids: assigned in order");

        // Dedupe happens before ids, so the kept calls stay densely numbered.
        auto const deduped = tool_call::extract(R"(
{"tool": "read", "file": "a.cpp"}
{"tool": "read", "file": "a.cpp"}
{"tool": "read", "file": "b.cpp"}
)");
        check(deduped.size() == 2, "ids: dedupe still runs");
        check(deduped[0].id == "call_0" && deduped[1].id == "call_1", "ids: dedupe keeps dense ids");

        // Re-extracting the same answer yields the same ids.
        std::string const answer = R"({"tool": "glob", "input": {"pattern": "*.cpp"}})";
        auto const        again  = tool_call::extract(answer);
        auto const        twice  = tool_call::extract(answer);
        check(!again.empty() && again[0].id == twice[0].id, "ids: stable across extraction");
    }

    void test_format() {
        tool_call::call const call{.name = "glob", .input = nlohmann::json{{"pattern", "*.cpp"}}, .block = {}};
        std::string const     ok = tool_call::format_result(call, "a.cpp\n", 0, true);
        check(ok == "### Tool: glob\na.cpp\n", "format_result is a compact heading plus output");
        check(!ok.contains("Input:"), "format_result does not echo the input");
        check(!ok.contains("Status: ok"), "format_result does not add a success status line");

        std::string const failed = tool_call::format_result(call, "boom\n", 2, false);
        check(failed == "### Tool: glob (failed, exit 2)\nboom\n", "format_result marks failure in the heading");
    }

    void test_batch() {
        // One block, several calls, with the tool and target inherited.
        auto const batch = tool_call::extract(R"(
```json
{"calls": [
  {"tool": "edit", "path": "src/a.cpp", "line": 10, "new": "x"},
  {"line": 20, "new": "y"},
  {"tool": "read", "file": "src/b.cpp"},
  {"head": 5}
]}
```
)");
        check(batch.size() == 4, "extract reads a calls array");
        check(batch[0].name == "edit" && batch[1].name == "edit", "a batch item inherits the previous tool");
        check(batch[0].input["path"] == "src/a.cpp" && batch[1].input["path"] == "src/a.cpp",
              "a batch item inherits the previous path");
        check(batch[1].input["line"] == 20, "a batch item keeps its own input");
        check(batch[2].name == "read" && batch[3].name == "read", "a batch switches tools");
        check(batch[3].input["file"] == "src/b.cpp", "a batch inherits the previous file");
        check(batch[3].input["head"] == 5, "a batch item keeps its own input after inheriting");

        // The envelope may name the tool once for every item.
        auto const seeded = tool_call::extract(R"({"tool": "grep", "calls": [{"pattern": "a"}, {"pattern": "b"}]})");
        check(seeded.size() == 2 && seeded[0].name == "grep" && seeded[1].name == "grep",
              "a calls envelope seeds the tool name");

        // A normal object is still a single call, not a batch.
        auto const single = tool_call::extract(R"({"tool": "glob", "input": {"pattern": "*.cpp"}})");
        check(single.size() == 1 && single[0].name == "glob", "a plain call is not a batch");

        // A different tool does not inherit the previous target: `path`/`file` are
        // tool-specific operands, so inheriting across a switch would be wrong.
        auto const switched = tool_call::extract(
          R"({"calls": [{"tool": "edit", "path": "a.cpp", "line": 1, "new": "x"}, {"tool": "grep", "pattern": "y"}]})");
        check(switched.size() == 2 && !switched[1].input.contains("path"),
              "a different tool does not inherit the previous target");
    }

    void test_replace_calls() {
        std::string const answer =
          "Let me check.\n\n```json\n{\"tool\": \"cli\", \"input\": {\"command\": \"echo hi\"}}\n```\n\nDone.";
        std::string const replaced = tool_call::replace_calls(answer, "### Tool: cli\nhi\n");
        check_equal(replaced,
                    "Let me check.\n\n### Tool: cli\nhi\n\nDone.\n",
                    "replace_calls swaps the JSON call for its result");
        check(!replaced.contains("```json"), "replace_calls removes the call fence");
        check_equal(tool_call::replace_calls("plain answer", ""),
                    "plain answer",
                    "replace_calls leaves a call-free answer alone");
        check_equal(tool_call::replace_calls("calling", "### Tool: read\nbody"),
                    "calling\n\n### Tool: read\nbody\n",
                    "replace_calls appends a block-only result after the answer");

        // DSML markup is normalized before parsing; replacement must still find
        // the original full-width byte ranges in the answer.
        std::string const dsml_invoke =
          "<｜126｜ invoke name=\"cli\">\n"
          "<｜126｜ parameter name=\"command\" string=\"true\">echo hi</｜126｜ parameter>\n"
          "</｜126｜ invoke>";
        std::string const dsml_wrapped = "<｜126｜ calls>\n" + dsml_invoke + "\n</｜126｜ calls>";

        check_equal(tool_call::replace_calls("Let me check.\n\n" + dsml_wrapped + "\n\nDone.", "### Tool: cli\nhi\n"),
                    "Let me check.\n\n### Tool: cli\nhi\n\nDone.\n",
                    "replace_calls removes wrapped full-width DSML preceded by prose");
        check_equal(tool_call::replace_calls("Let me check.\n\n" + dsml_invoke + "\n\nDone.", "### Tool: cli\nhi\n"),
                    "Let me check.\n\n### Tool: cli\nhi\n\nDone.\n",
                    "replace_calls removes full-width DSML followed by prose");
        check_equal(tool_call::replace_calls("Before\n\n" + dsml_invoke + "\n\nAfter", ""),
                    "Before\n\nAfter\n",
                    "replace_calls preserves prose around DSML when results are empty");

        std::string const second_invoke =
          "<｜126｜ invoke name=\"glob\">\n"
          "<｜126｜ parameter name=\"pattern\" string=\"true\">*.cpp</｜126｜ parameter>\n"
          "</｜126｜ invoke>";
        check_equal(tool_call::replace_calls("First.\n" + dsml_invoke + "\n" + second_invoke + "\nLast.",
                                             "### Tool: cli\nhi\n### Tool: glob\na.cpp\n"),
                    "First.\n\n### Tool: cli\nhi\n### Tool: glob\na.cpp\n\nLast.\n",
                    "replace_calls removes multiple DSML calls in one answer");
    }

    void test_annotation() {
        tool_call::call call{
          .name  = "cli",
          .input = {{"command", {"git", "status", "--short"}}, {"_description", "Show working tree status"}},
          .block = {},
        };
        tool_call::take_annotation(call);
        check_equal(call.description, "Show working tree status", "annotation moves to call.description");
        check(!call.input.contains("_description"), "annotation is removed from input");
        check(call.input.contains("command"), "ordinary input survives annotation extraction");
        check_equal(tool_call::describe(call),
                    "cli Show working tree status \xE2\x80\x94 git status --short",
                    "describe includes the annotation");
        check_equal(tool_call::describe(call, false), "cli git status --short", "describe can hide the annotation");

        auto const extracted =
          tool_call::extract(R"({"tool":"cli","input":{"command":["ls"],"_description":"List files"}})");
        check(extracted.size() == 1, "annotation call is extracted");
        if (extracted.size() == 1) {
            check_equal(extracted[0].description, "List files", "extract takes the annotation");
            check(!extracted[0].input.contains("_description"), "extract strips the annotation");
        }
    }

    void test_describe() {
        check_equal(
          tool_call::describe({
            .name  = "read",
            .input = {{"file", "tools/x.cpp"}, {"head", 631}},
            .block = {},
        }),
          "read tools/x.cpp (1-631)",
          "describe read head");
        check_equal(
          tool_call::describe({
            .name  = "read",
            .input = {{"file", "tools/x.cpp"}, {"offset", 399}, {"head", 233}},
            .block = {},
        }),
          "read tools/x.cpp (399-631)",
          "describe read offset");
        check_equal(
          tool_call::describe({
            .name  = "edit",
            .input = {{"path", "a.cpp"}, {"line", 10}, {"end", 12}, {"new", "x"}},
            .block = {},
        }),
          "edit a.cpp (10-12)",
          "describe edit range");
        check_equal(
          tool_call::describe({
            .name  = "grep",
            .input = {{"pattern", "TODO"}, {"path", "src"}},
            .block = {},
        }),
          "grep \"TODO\"",
          "describe grep");
        check_equal(
          tool_call::describe({.name = "cli", .input = {{"command", {"git", "status", "--short"}}}, .block = {}}),
          "cli git status --short",
          "describe cli");
        check_equal(tool_call::describe({.name = "glob", .input = {{"pattern", "**/*.cpp"}}, .block = {}}),
                    "glob \"**/*.cpp\"",
                    "describe glob");
        check_equal(
          tool_call::describe({
            .name  = "write",
            .input = {{"file", "out.txt"}, {"content", "x"}},
            .block = {},
        }),
          "write out.txt",
          "describe write");
    }

} // namespace

int main() {
    test_parse();
    test_parse_shapes();
    test_extract();
    test_dsml();
    test_batch();
    test_format();
    test_replace_calls();
    test_ids();
    test_annotation();
    test_describe();
    if (failures != 0) {
        std::println(stderr, "{} tool-call check(s) failed", failures);
        return 1;
    }
    std::println("all tool-call tests passed");
    return 0;
}
