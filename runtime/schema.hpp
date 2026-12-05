#pragma once

// Tool input declarations, generalized for this dispatcher.
//
// opencode describes each tool's input with an annotated `Schema.Struct` and
// hangs it off the tool registration. The same idea, ported: a prompt declares
// a `schema::input` (typed parameters/operands) and the declaration is stored on
// its `prompt_descriptor` — there is no second registry. The declaration drives
// the prompt's `Options:` help block, its completion candidates, the AI-facing
// JSON Schema `.tools` emits, and the `schema::parse` step that turns a model's
// JSON tool call into argv. The prompt's name and summary are not repeated here:
// the descriptor already owns them.
//
// `from_help` remains a best-effort fallback for prompts that have not declared
// one yet. It is catalog-only: it can describe a prompt, but it cannot be the
// execution contract of a tool call (see `sdk/tool_call.hpp`).

#include "completion.hpp"

#include <cstddef>
#include <cstdint>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dana::json_schema {
    class Schema;
} // namespace dana::json_schema

namespace dana::schema {

    // The parameter types the CLI can express. Strings and value flags dominate;
    // booleans are value-less flags.
    enum struct [[nodiscard]] type : std::uint8_t {
        boolean,
        string,
        integer,
        // A nested JSON value carried as one `--name <json>` argument. The
        // subschema is an opaque literal here so this header stays JSON-free;
        // `tool_call.cpp` parses and validates it.
        json,
    };

    [[nodiscard]] std::string_view to_string(type value);

    struct [[nodiscard]] parameter {
        std::string              name; // flag without its prefix ("head"); the flag is `--head`
        std::string              description;
        type                     kind        = type::boolean;
        bool                     required    = false;
        bool                     takes_value = false; // false: a value-less flag
        bool                     repeatable  = false; // true: the flag may appear several times
        std::vector<std::string> enum_values;         // non-empty: the allowed values
        std::string              value_placeholder;   // "N", "MODE", ... for help rendering
        // What precedes `name` on the command line. `--` for an ordinary flag; `+`
        // for a mode toggle such as clang-tidy's `+fix`. A `+` flag has no short alias.
        std::string flag_prefix = "--";
        std::string alias; // short flag without dashes ("h"); "" for none
        // Only for `type::json`: the JSON Schema literal the value must satisfy.
        // A string literal owned by the prompt's translation unit; never freed.
        char const* subschema_json                    = nullptr;
        // Filled by the registry from `subschema_json` (compiled once); opaque so
        // this header stays JSON-free. Null means "parse on demand" (unit tests).
        json_schema::Schema const* compiled_subschema = nullptr;
    };

    // A documented positional operand (a FILE, a PATTERN, ...). Schemas keep these
    // for the AI-facing description; the CLI parse lives in the prompt itself.
    struct [[nodiscard]] operand {
        std::string name;
        std::string description;
        bool        required = false;
        bool        variadic = false;
    };

    // The typed input of a prompt that is also a callable tool. It carries only
    // the parameters and operands; the tool's name and description come from the
    // `prompt_descriptor` it is attached to.
    struct [[nodiscard]] input {
        std::vector<parameter> parameters;
        std::vector<operand>   operands;
    };

    // Factories: keep prompt files free of aggregate-initialization noise (and the
    // `-Wmissing-field-initializers` warnings that come with it).
    parameter bool_flag(std::string name, std::string description, std::string alias = {});
    // A `+name` mode toggle (clang-tidy's `+fix`, `+headers`, ...), not a `--flag`.
    parameter mode_flag(std::string name, std::string description);
    parameter
    str_flag(std::string name, std::string description, std::string placeholder = "VALUE", std::string alias = {});
    parameter int_flag(std::string name, std::string description, std::string alias = {});
    parameter
    enum_flag(std::string name, std::string description, std::vector<std::string> values, std::string alias = {});
    // A value flag that may be repeated (`--include a --include b`).
    parameter
    multi_flag(std::string name, std::string description, std::string placeholder = "VALUE", std::string alias = {});

    // A nested JSON value carried as one `--name <json>` argument. `subschema_json`
    // is an opaque literal parsed by `tool_call.cpp` (this header stays JSON-free).
    struct [[nodiscard]] json_blob_options {
        std::string name;
        std::string description;
        char const* subschema_json = nullptr;
        bool        required       = false;
    };

    parameter json_blob(json_blob_options opts);

    operand argument(std::string name, std::string description, bool required = false, bool variadic = false);
    input   make_input(std::vector<parameter> parameters, std::vector<operand> operands = {});

    // Derive an input declaration from a prompt's help text: the `Options:` block
    // supplies the flags (a `N`/`MODE`-style placeholder means the flag takes a
    // value). Used for prompts that have not declared a schema; catalog-only,
    // never executable.
    input from_help(std::string_view help);

    // Renderers. `to_json` is implemented in `sdk/tool_call.cpp` (the JSON-aware
    // translation unit), so this header stays free of nlohmann.
    [[nodiscard]] std::string to_json(std::string_view name, std::string_view summary, input const& value); // pretty
                                                                                                            // JSON
                                                                                                            // Schema
    [[nodiscard]] std::string
    to_markdown(std::string_view name, std::string_view summary, input const& value); // an AI-facing description
    [[nodiscard]] std::string render_options(input const& value, std::string_view extra = {});

    // Completion from the schema: the flags and, after a value flag, its enum
    // values. A prompt's own `complete_fn` still adds positional candidates.
    void complete(input const& value, completion_request const& req, std::ostream& os);

} // namespace dana::schema
