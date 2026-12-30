#pragma once

// The tool-call layer: the JSON face of a prompt's `schema::input` declaration.
//
// opencode hands a model a tool list and receives structured `tool_calls`. The
// web providers this dispatcher talks to have no such channel, so the protocol
// is a fenced ```json block:
//
//     {"tool": "grep", "input": {"pattern": "TODO", "path": "src"}}
//
// This header owns the three steps that are provider-independent:
//
//   * `extract`   — find the calls in an AI answer,
//   * `parse`     — turn a call's `input` into the prompt's argv (the contract),
//   * `to_argv`   — resolve the tool name and parse in one step,
//   * `format_result` — the `### Tool:` block fed back to the model.
//
// `.tools.run` is a thin sink over these; a future `.agent` loop reuses them
// unchanged. JSON lives here, not in `schema.hpp`, so prompt translation units
// do not pay for nlohmann.

#include "schema.hpp"
#include "stage.hpp"

#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace dana::schema {

    // The JSON-Schema object `.tools` emits (and `to_json` dumps). It carries the
    // internal `x-flag` / `x-positional` mapping metadata, so it is for Dana's own
    // catalog, not for a provider.
    [[nodiscard]] nlohmann::ordered_json
    to_json_value(std::string_view name, std::string_view summary, input const& value);

    // The canonical, model-visible schema: the same input declaration without the
    // internal `x-*` mapping metadata. Provider adapters serialize from this.
    [[nodiscard]] nlohmann::ordered_json
    input_to_json(std::string_view name, std::string_view summary, input const& value);

    // Turn a model's `input` object into argv tokens for the prompt's own parser.
    // Throws usage_error on an unknown key, a wrong type, a bad enum value or a
    // missing required parameter/operand. This is the execution contract: a flag
    // `.tools` advertises must parse here, and an unadvertised input is rejected.
    [[nodiscard]] std::vector<std::string> parse(input const& value, nlohmann::json const& input);

} // namespace dana::schema

namespace dana::tool_call {

    // Where a call came from. The transport only changes how the call arrives;
    // every source resolves to the same `call` and the same `tool_result`.
    enum struct [[nodiscard]] call_source : std::uint8_t {
        native,     // provider structured tool_calls
        text_json,  // bare JSON / {"calls": [...]}
        text_dsml,  // DeepSeek/Anthropic inline markup
        text_fence, // fenced ```json block
        tools_run,  // .tools.run
    };

    // One call found in an AI answer.
    struct call {
        std::string    name;
        nlohmann::json input;
        std::string    block; // the fenced body the call came from

        // Appended after the original fields so existing positional aggregate
        // initialization (`{"read", {...}, {}}`) keeps compiling.
        // NOLINTBEGIN(readability-redundant-member-init) — `{}` keeps GCC's
        // -Wmissing-field-initializers quiet for the shorter aggregate form.
        std::string    id{};                // provider id, or call_<turn>_<index>
        std::string    session_id{};        // identity scope (empty for a chain)
        std::string    turn_id{};           // assistant message/turn identity
        call_source    source = call_source::text_json;
        nlohmann::json provider_metadata{}; // e.g. an Anthropic block index
        std::string    description{};       // optional `_description` annotation
        // NOLINTEND(readability-redundant-member-init)
    };

    // Move the reserved `_description` annotation out of `value.input` into
    // `value.description`. The annotation is protocol-level, not tool input, so
    // it must be removed before schema parsing, policy and execution.
    void take_annotation(call& value);

    // Every `{"tool": …}` object in `text`: a bare JSON document, a JSON array, a
    // `{"calls": [...]}` batch, or any fenced ```json block (untagged blocks are
    // tried too). In a batch, an item may omit `tool` and `path`/`file` to reuse
    // the previous item's. A block that is valid JSON without a `tool` key (and
    // no `calls` array) is ignored, so ordinary code samples and `.delegate`
    // output are never mistaken for calls.
    [[nodiscard]] std::vector<call> extract(std::string_view text);

    // `find_tool(name)` + `schema::parse`. Throws usage_error when the name is
    // unknown or the prompt declares no input schema (i.e. is not a tool).
    [[nodiscard]] std::vector<std::string> to_argv(call const& value);

    // A one-line, human-readable label for a call, for progress output:
    // `read tools/x.cpp (1-631)`, `grep "TODO"`, `cli git status --short`. The
    // full JSON is the model's protocol, not something a person wants to read.
    [[nodiscard]] std::string describe(std::string_view name, nlohmann::json const& input);
    [[nodiscard]] std::string describe(call const& value, bool include_description = true);

    // A string or string-array field from a call's JSON input. Missing or
    // non-string entries are skipped.
    [[nodiscard]] std::vector<std::string> input_strings(nlohmann::json const& input, std::string_view key);

    // The model-facing result block, kept compact because it is replayed on
    // every later turn:
    //
    //     ### Tool: grep
    //     <output>
    //
    // A failed call marks the heading (`### Tool: grep (failed, exit 2)`) instead
    // of adding a separate status line.
    [[nodiscard]] std::string format_result(call const& value, std::string_view output, int exit_code, bool ok);

    // Replace the tool-call block(s) in an assistant answer with `results`,
    // keeping the surrounding prose. Used for chat transcripts and `.tools.run`
    // so the model's JSON call is not echoed beside its result.
    [[nodiscard]] std::string replace_calls(std::string_view text, std::string_view results);

} // namespace dana::tool_call
