#include "tool_call.hpp"

#include "../extract/document.hpp"
#include "./basic_context.hpp"
#include "core/strings.hpp"
#include "errors.hpp"
#include "schema_normalize.hpp"
#include "tool_registry.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dana::schema {

    namespace {

        std::string scalar_to_string(nlohmann::json const& value, std::string_view key, std::string_view kind) {
            if (value.is_string()) {
                return value.get<std::string>();
            }
            if (value.is_number_integer()) {
                return std::to_string(value.get<std::int64_t>());
            }
            if (value.is_number_unsigned()) {
                return std::to_string(value.get<std::uint64_t>());
            }
            if (value.is_boolean()) {
                return value.get<bool>() ? "true" : "false";
            }
            throw usage_error{std::format("tool input '{}': expected {}, got {}\n", key, kind, value.type_name())};
        }

        using dana::text::lower;

        // Operands are documented in upper case (`PATTERN`) but exposed to a model in
        // lower case (`pattern`), the spelling every tool schema uses.
        std::string operand_key(operand const& op) {
            return lower(op.name);
        }

        bool is_known_key(input const& value, std::string_view key) {
            return std::ranges::any_of(
                     value.parameters,
                     [&](parameter const& par) {
                         return par.name == key || (!par.input_alias.empty() && par.input_alias == key);
                     }) ||
                   std::ranges::any_of(value.operands, [&](operand const& op) {
                       return operand_key(op) == key;
                   });
        }

    } // namespace

    namespace {

        // The property schema for one parameter. `internal` adds the `x-flag`
        // mapping metadata that only Dana's own catalog uses.
        nlohmann::ordered_json parameter_property(parameter const& par, bool internal) {
            using nlohmann::ordered_json;
            ordered_json      property;
            std::string const base = std::string(to_string(par.kind));
            if (par.repeatable && par.kind != type::boolean) {
                // `schema::parse` accepts a lone scalar for a repeatable flag, so the
                // advertised schema must accept it too or the two disagree. A boolean
                // flag is not list-valued in `schema::parse`, so it stays scalar.
                property["type"]  = ordered_json::array({base, "array"});
                property["items"] = ordered_json{
                  {"type", base},
                };
            } else {
                property["type"] = base;
            }
            if (!par.description.empty()) {
                property["description"] = par.description;
            }
            if (!par.enum_values.empty()) {
                property["enum"] = par.enum_values;
            }
            if (internal) {
                property["x-flag"] = par.flag_prefix + par.name;
            }
            return property;
        }

        nlohmann::ordered_json
        build_json(std::string_view name, std::string_view summary, input const& value, bool internal) {
            using nlohmann::ordered_json;
            ordered_json out;
            out["name"]        = name;
            out["description"] = summary;

            ordered_json properties = ordered_json::object();
            ordered_json required   = ordered_json::array();
            for (auto const& par : value.parameters) {
                properties[par.name] = parameter_property(par, internal);
                if (par.required) {
                    required.push_back(par.name);
                }
            }
            for (auto const& op : value.operands) {
                ordered_json property;
                // `schema::parse` accepts a lone scalar or an array for an operand, so
                // advertise both; a non-variadic operand accepts exactly one value.
                property["type"]  = ordered_json::array({"string", "array"});
                property["items"] = ordered_json{
                  {"type", "string"},
                };
                if (!op.variadic) {
                    property["minItems"] = 1;
                    property["maxItems"] = 1;
                }
                if (!op.description.empty()) {
                    property["description"] = op.description;
                }
                if (internal) {
                    property["x-positional"] = true;
                }
                std::string const key = operand_key(op);
                properties[key]       = std::move(property);
                if (op.required) {
                    required.push_back(key);
                }
            }
            out["input"] = ordered_json{
              {                "type",              "object"},
              {          "properties", std::move(properties)},
              {            "required",              required},
              {"additionalProperties",                 false},
            };
            return out;
        }

    } // namespace

    nlohmann::ordered_json to_json_value(std::string_view name, std::string_view summary, input const& value) {
        auto schema     = build_json(name, summary, value, true);
        schema["input"] = schema_normalize::normalize(schema["input"]);
        return schema;
    }

    nlohmann::ordered_json input_to_json(std::string_view name, std::string_view summary, input const& value) {
        auto schema     = build_json(name, summary, value, false);
        schema["input"] = schema_normalize::normalize(schema["input"]);
        return schema;
    }

    std::vector<std::string> parse(input const& value, nlohmann::json const& input) {
        if (!input.is_object()) {
            throw usage_error{"tool input must be a JSON object\n"};
        }

        std::vector<std::string> argv;

        for (auto const& par : value.parameters) {
            auto it = input.find(par.name);
            if (it == input.end() && !par.input_alias.empty()) {
                it = input.find(par.input_alias);
            }
            if (it == input.end()) {
                if (par.required) {
                    throw usage_error{std::format("tool input: missing required '{}'\n", par.name)};
                }
                continue;
            }

            if (par.kind == type::boolean) {
                if (!it->is_boolean()) {
                    throw usage_error{
                      std::format("tool input '{}': expected boolean, got {}\n", par.name, it->type_name())};
                }
                if (it->get<bool>()) {
                    argv.push_back(par.flag_prefix + par.name);
                }
                continue;
            }

            auto const push_one = [&](nlohmann::json const& item) {
                if (par.kind == type::integer && !item.is_number_integer() && !item.is_number_unsigned()) {
                    throw usage_error{
                      std::format("tool input '{}': expected integer, got {}\n", par.name, item.type_name())};
                }
                if (par.kind == type::string && !item.is_string()) {
                    throw usage_error{
                      std::format("tool input '{}': expected string, got {}\n", par.name, item.type_name())};
                }
                std::string scalar = scalar_to_string(item, par.name, to_string(par.kind));
                if (!par.enum_values.empty() && std::ranges::find(par.enum_values, scalar) == par.enum_values.end()) {
                    throw usage_error{
                      std::format("tool input '{}': '{}' is not one of the allowed values\n", par.name, scalar)};
                }
                argv.push_back(par.flag_prefix + par.name);
                argv.push_back(std::move(scalar));
            };

            if (par.repeatable) {
                // A model often sends a lone string for a list-valued flag; treat it
                // as one occurrence instead of rejecting the call.
                if (it->is_array()) {
                    for (auto const& item : *it) {
                        push_one(item);
                    }
                } else {
                    push_one(*it);
                }
            } else {
                push_one(*it);
            }
        }

        for (auto const& op : value.operands) {
            std::string const key = operand_key(op);
            auto const        it  = input.find(key);
            if (it == input.end()) {
                if (op.required) {
                    throw usage_error{std::format("tool input: missing required '{}'\n", key)};
                }
                continue;
            }
            // An operand is a string (a path, a pattern, a command word). Keep this
            // strict: the canonical schema advertises `string`, so accepting a
            // coerced number here would make the two disagree.
            auto const push_operand = [&](nlohmann::json const& item) {
                if (!item.is_string()) {
                    throw usage_error{std::format("tool input '{}': expected string, got {}\n", key, item.type_name())};
                }
                argv.push_back(item.get<std::string>());
            };
            if (op.variadic) {
                // Accept both the advertised array and a lone value, so one file or
                // one command does not need to be wrapped by the model.
                if (it->is_array()) {
                    for (auto const& item : *it) {
                        push_operand(item);
                    }
                } else {
                    push_operand(*it);
                }
            } else if (it->is_array()) {
                if (it->size() != 1) {
                    throw usage_error{
                      std::format("tool input '{}': expected a single value, got {} values\n", key, it->size())};
                }
                push_operand((*it)[0]);
            } else {
                push_operand(*it);
            }
        }

        for (auto const& [key, unused] : input.items()) {
            (void) unused;
            if (!is_known_key(value, key)) {
                throw usage_error{std::format("tool input: unknown parameter '{}'\n", key)};
            }
        }

        return argv;
    }

} // namespace dana::schema

namespace dana::tool_call {

    namespace {

        // The call's parameters. Models disagree on the envelope: the documented form
        // nests them under `input`, some use the OpenAI-style `arguments`/`parameters`,
        // and some put them beside `tool` directly. Accept all three, and a JSON string
        // holding the object (a provider that double-encodes).
        nlohmann::json input_of(nlohmann::json const& value) {
            for (char const* key : {"input", "arguments", "parameters"}) {
                auto const it = value.find(key);
                if (it == value.end() || it->is_null()) {
                    continue;
                }
                if (it->is_object()) {
                    return *it;
                }
                if (it->is_string()) {
                    if (auto parsed = nlohmann::json::parse(it->get<std::string>(), nullptr, false); parsed.is_object())
                    {
                        return parsed;
                    }
                }
                return *it;
            }

            // Flat shape: everything except the call envelope is the input.
            nlohmann::json input = nlohmann::json::object();
            for (auto const& [key, item] : value.items()) {
                if (key == "tool" || key == "id" || key == "type") {
                    continue;
                }
                input[key] = item;
            }
            return input;
        }

        // Models often run the opening fence straight into the prose
        // ("…then I will.```json"), but the Markdown parser is line-oriented and
        // would miss it, so the loop would stop as if the answer had no call. Put
        // every fence run on its own line before parsing. A fence already at the
        // start of a line is untouched.
        std::string break_inline_fences(std::string_view text) {
            std::string out;
            out.reserve(text.size() + 8);
            for (std::size_t i = 0; i < text.size();) {
                char const marker = text[i];
                bool const fence  = (marker == '`' || marker == '~') && i + 2 < text.size() && text[i + 1] == marker &&
                                    text[i + 2] == marker;
                if (fence && !out.empty() && out.back() != '\n') {
                    out += '\n';
                }
                out += text[i++];
            }
            return out;
        }

        // Models routinely put source code inside a JSON string and escape it as
        // if it were C/C++ (`\v`, `\0`, `\x41`, ...), which JSON rejects. One bad
        // escape used to discard the whole call, so the loop silently stopped.
        // Double the backslash of any escape JSON does not define, leaving valid
        // ones (`\" \\ \/ \b \f \n \r \t \uXXXX`) untouched.
        std::string repair_json_escapes(std::string_view text) {
            std::string out;
            out.reserve(text.size() + 8);
            for (std::size_t i = 0; i < text.size(); ++i) {
                char const c = text[i];
                if (c != '\\') {
                    out += c;
                    continue;
                }
                if (i + 1 >= text.size()) {
                    out += "\\\\";
                    continue;
                }
                char const next = text[i + 1];
                switch (next) {
                    case '"':
                    case '\\':
                    case '/':
                    case 'b':
                    case 'f':
                    case 'n':
                    case 'r':
                    case 't':
                        out += c;
                        out += next;
                        ++i;
                        break;
                    case 'u': {
                        bool const hex =
                          i + 5 < text.size() && std::isxdigit(static_cast<std::uint8_t>(text[i + 2])) != 0 &&
                          std::isxdigit(static_cast<std::uint8_t>(text[i + 3])) != 0 &&
                          std::isxdigit(static_cast<std::uint8_t>(text[i + 4])) != 0 &&
                          std::isxdigit(static_cast<std::uint8_t>(text[i + 5])) != 0;
                        if (hex) {
                            out += c;
                            out += next;
                            ++i;
                        } else {
                            out += "\\\\";
                        }
                        break;
                    }
                    default: out += "\\\\"; break;
                }
            }
            return out;
        }

        // One fenced block can hold several calls as a `calls` array, so a model
        // does not need a new block per call. A later item may omit `tool` to
        // reuse the previous name and `path`/`file` to reuse the previous target,
        // which keeps repeated edits to one file short:
        //
        //     {"calls": [
        //       {"tool": "edit", "path": "src/a.cpp", "line": 10, "new": "..."},
        //       {"line": 20, "new": "..."}
        //     ]}
        void append_batch(
          std::vector<call>&    calls,
          nlohmann::json const& batch,
          std::string_view      block,
          call_source           source,
          std::string           previous_tool = {}) {
            nlohmann::json previous_input = nlohmann::json::object();
            for (auto const& item : batch) {
                if (!item.is_object()) {
                    continue;
                }
                std::string name          = previous_tool;
                bool        explicit_tool = false;
                if (auto const tool = item.find("tool"); tool != item.end() && tool->is_string()) {
                    name          = tool->get<std::string>();
                    explicit_tool = true;
                }
                if (name.empty()) {
                    continue;
                }
                nlohmann::json input = input_of(item);
                // Only a continuation of the same tool may reuse its target: a
                // different tool names a different operand (`path` vs `file`), so
                // inheriting across a switch would send an unknown key.
                bool const same_tool = !explicit_tool || name == previous_tool;
                if (same_tool) {
                    for (char const* key : {"path", "file"}) {
                        if (input.contains(key)) {
                            continue;
                        }
                        if (auto const previous = previous_input.find(key); previous != previous_input.end()) {
                            input.emplace(key, *previous);
                        }
                    }
                }
                call found;
                found.name   = name;
                found.input  = std::move(input);
                found.block  = std::string(block);
                found.source = source;
                take_annotation(found);
                previous_tool  = found.name;
                previous_input = found.input;
                calls.push_back(std::move(found));
            }
        }

        // A top-level array may nest further arrays, so this recurses; the depth is the
        // JSON document's own, which nlohmann already bounded when it parsed.
        // NOLINTNEXTLINE(misc-no-recursion)
        void
        append_call(std::vector<call>& calls, nlohmann::json const& value, std::string_view block, call_source source) {
            if (value.is_object()) {
                if (auto const batch = value.find("calls"); batch != value.end() && batch->is_array()) {
                    std::string seed;
                    if (auto const tool = value.find("tool"); tool != value.end() && tool->is_string()) {
                        seed = tool->get<std::string>();
                    }
                    append_batch(calls, *batch, block, source, std::move(seed));
                    return;
                }
                auto const tool = value.find("tool");
                if (tool == value.end() || !tool->is_string()) {
                    return;
                }
                call found;
                found.name   = tool->get<std::string>();
                found.input  = input_of(value);
                found.block  = std::string(block);
                found.source = source;
                take_annotation(found);
                calls.push_back(std::move(found));
            } else if (value.is_array()) {
                for (auto const& item : value) {
                    append_call(calls, item, block, source);
                }
            }
        }

        // DeepSeek V4.1 (and Anthropic-style) inline tool markup. The site emits the
        // calls as text, not as structured `tool_calls`:
        //
        //     <｜｜DSML｜｜ calls>
        //     <｜｜DSML｜｜ invoke name="cli">
        //     <｜｜DSML｜｜ parameter name="command" string="false">["git", "status"]</｜｜DSML｜｜ parameter>
        //     </｜｜DSML｜｜ invoke>
        //     </｜｜DSML｜｜ calls>
        //
        // The token that prefixes every tag varies by dialect (`｜｜DSML｜｜`, a bare
        // `｜DSML｜`/`DSML`, `｜tool▁calls｜`, or nothing at all), so the normaliser strips
        // any `｜…｜` wrapper and the bare markers between `<` and the tag name.

        bool is_fullwidth_bar(std::string_view text, std::size_t pos) {
            return text.substr(pos, 3) == "\xEF\xBD\x9C";
        }

        struct mapped_dsml {
            std::string              text;
            std::vector<std::size_t> origin; // origin[k] is the original byte of text[k]
        };

        mapped_dsml normalize_dsml_mapped(std::string_view text) {
            mapped_dsml out;
            out.text.reserve(text.size());
            out.origin.reserve(text.size());
            auto const push = [&](char value, std::size_t at) {
                out.text += value;
                out.origin.push_back(at);
            };
            std::size_t i = 0;
            while (i < text.size()) {
                if (text[i] != '<') {
                    push(text[i], i);
                    ++i;
                    continue;
                }
                push('<', i);
                ++i;
                if (i < text.size() && text[i] == '/') {
                    push('/', i);
                    ++i;
                }
                // Drop whitespace and the dialect token before the tag name.
                for (;;) {
                    if (i < text.size() && std::isspace(static_cast<std::uint8_t>(text[i])) != 0) {
                        ++i;
                        continue;
                    }
                    if (is_fullwidth_bar(text, i)) {
                        std::size_t close = i + 3;
                        while (close + 3 <= text.size() && !is_fullwidth_bar(text, close)) {
                            close += 1;
                        }
                        if (close + 3 <= text.size()) {
                            i = close + 3;
                            continue;
                        }
                    }
                    if (text.substr(i, 3) == "126") {
                        i += 3;
                        continue;
                    }
                    if (text.substr(i, 4) == "DSML") {
                        i += 4;
                        continue;
                    }
                    break;
                }
            }
            return out;
        }

        std::string attribute_value(std::string_view tag, std::string_view name) {
            std::string const needle = std::string(name) + "=\"";
            auto const        at     = tag.find(needle);
            if (at == std::string_view::npos) {
                return {};
            }
            auto const start = at + needle.size();
            auto const end   = tag.find('"', start);
            if (end == std::string_view::npos) {
                return {};
            }
            return std::string(tag.substr(start, end - start));
        }

        using dana::text::trim_view;

        // A parameter value: `string="true"` is raw text; anything else is JSON, with
        // a literal fallback. The fused `name="x": value}` shape a model occasionally
        // emits is repaired before the JSON attempt.
        nlohmann::json dsml_value(std::string_view raw, std::string_view declared) {
            if (declared == "true") {
                return std::string(raw);
            }
            std::string_view value = trim_view(raw);
            auto const       parse = [](std::string_view candidate) -> nlohmann::json {
                return nlohmann::json::parse(candidate, nullptr, false);
            };
            if (auto parsed = parse(value); !parsed.is_discarded()) {
                return parsed;
            }
            if (value.starts_with(':')) {
                value = trim_view(value.substr(1));
                if (value.ends_with('}')) {
                    value = trim_view(value.substr(0, value.size() - 1));
                }
                if (auto parsed = parse(value); !parsed.is_discarded()) {
                    return parsed;
                }
            }
            return std::string(value);
        }

        std::optional<std::int64_t> integer_at(nlohmann::json const& input, std::string_view key) {
            auto const it = input.find(std::string(key));
            if (it == input.end()) {
                return std::nullopt;
            }
            if (it->is_number_integer()) {
                return it->get<std::int64_t>();
            }
            if (it->is_number_unsigned()) {
                return static_cast<std::int64_t>(it->get<std::uint64_t>());
            }
            return std::nullopt;
        }

        std::string string_at(nlohmann::json const& input, std::string_view key) {
            auto const it = input.find(std::string(key));
            if (it == input.end() || !it->is_string()) {
                return {};
            }
            return it->get<std::string>();
        }

        std::string join_command(nlohmann::json const& value) {
            if (value.is_string()) {
                return value.get<std::string>();
            }
            if (!value.is_array()) {
                return {};
            }
            std::string out;
            for (auto const& item : value) {
                if (!out.empty()) {
                    out += ' ';
                }
                out += item.is_string() ? item.get<std::string>() : item.dump();
            }
            return out;
        }

        // The end (one past the closing brace) of the JSON object starting at
        // `open`, or nothing when it is unterminated. Strings and escapes are
        // skipped so a `}` inside a source snippet does not close the object
        // early. This lets a bare call be sliced out of surrounding prose.
        std::optional<std::size_t> object_end(std::string_view text, std::size_t open) {
            int  depth     = 0;
            bool in_string = false;
            bool escaped   = false;
            for (std::size_t i = open; i < text.size(); ++i) {
                char const c = text[i];
                if (in_string) {
                    if (escaped) {
                        escaped = false;
                    } else if (c == '\\') {
                        escaped = true;
                    } else if (c == '"') {
                        in_string = false;
                    }
                    continue;
                }
                if (c == '"') {
                    in_string = true;
                } else if (c == '{') {
                    ++depth;
                } else if (c == '}') {
                    --depth;
                    if (depth == 0) {
                        return i + 1;
                    }
                }
            }
            return std::nullopt;
        }

        std::string clip(std::string text, std::size_t limit) {
            if (text.size() <= limit) {
                return text;
            }
            text.resize(limit);
            text += "…";
            return text;
        }

        // A planner sometimes repeats the same call in one answer (five identical
        // reads, say). Running it again only repeats the result and burns context,
        // so keep the first occurrence of each name+input pair.
        void dedupe(std::vector<call>& calls) {
            std::unordered_set<std::string> seen;
            std::vector<call>               unique;
            unique.reserve(calls.size());
            for (auto& call : calls) {
                std::string key  = call.name;
                key             += '\0';
                key             += call.input.dump();
                if (seen.insert(std::move(key)).second) {
                    unique.push_back(std::move(call));
                }
            }
            calls = std::move(unique);
        }

        std::vector<call> parse_dsml(std::string_view text) {
            mapped_dsml const  mapped     = normalize_dsml_mapped(text);
            std::string const& normalized = mapped.text;
            // Require a wrapper or at least one parameter, so prose that merely shows
            // an `<invoke>` example is not mistaken for a call.
            if (!normalized.contains("<calls>") && !normalized.contains("<tool_calls>") &&
                !normalized.contains("<function_calls>") && !normalized.contains("<parameter"))
            {
                return {};
            }
            std::vector<call> calls;
            std::size_t       pos = 0;
            while (true) {
                auto const invoke = normalized.find("<invoke", pos);
                if (invoke == std::string::npos) {
                    break;
                }
                auto const open_end = normalized.find('>', invoke);
                if (open_end == std::string::npos) {
                    break;
                }
                auto const close = normalized.find("</invoke>", open_end + 1);
                if (close == std::string::npos) {
                    break;
                }
                std::string_view const open_tag(normalized.data() + invoke, open_end - invoke + 1);
                std::string_view const body(normalized.data() + open_end + 1, close - open_end - 1);
                pos = close + 9;

                std::string const name = attribute_value(open_tag, "name");
                if (name.empty()) {
                    continue;
                }

                nlohmann::json input = nlohmann::json::object();
                std::size_t    p     = 0;
                while (true) {
                    auto const param = body.find("<parameter", p);
                    if (param == std::string_view::npos) {
                        break;
                    }
                    auto const param_close = body.find("</parameter>", param);
                    if (param_close == std::string_view::npos) {
                        break;
                    }
                    std::string_view const segment = body.substr(param + 10, param_close - (param + 10));
                    p                              = param_close + 12;

                    std::string_view attrs = segment;
                    std::string_view value;
                    if (auto const gt = segment.find('>'); gt != std::string_view::npos) {
                        attrs = segment.substr(0, gt);
                        value = segment.substr(gt + 1);
                    } else if (auto const name_at = segment.find("name=\""); name_at != std::string_view::npos) {
                        // No `>`: attributes and value are fused; the value starts
                        // after the name attribute's closing quote.
                        if (auto const quote = segment.find('"', name_at + 6); quote != std::string_view::npos) {
                            value = segment.substr(quote + 1);
                        }
                    }

                    std::string const param_name = attribute_value(attrs, "name");
                    if (param_name.empty()) {
                        continue;
                    }
                    input[param_name] = dsml_value(value, attribute_value(attrs, "string"));
                }

                call found;
                found.name                       = name;
                found.input                      = std::move(input);
                // Keep the original markup (including dialect tokens) so callers
                // can locate and replace the exact bytes in the answer.
                std::size_t const original_begin = mapped.origin[invoke];
                std::size_t const original_end   = mapped.origin[close + 8] + 1;
                found.block  = std::string(text.substr(original_begin, original_end - original_begin));
                found.source = call_source::text_dsml;
                take_annotation(found);
                calls.push_back(std::move(found));
            }
            return calls;
        }

        // Original byte ranges occupied by DSML calls (and any wrapper that
        // contains only calls), so replace_calls can remove the markup from the
        // unnormalized answer.
        std::vector<std::pair<std::size_t, std::size_t>> dsml_call_spans(std::string_view text) {
            mapped_dsml const  mapped     = normalize_dsml_mapped(text);
            std::string const& normalized = mapped.text;
            auto const&        origin     = mapped.origin;

            struct normalized_range {
                std::size_t begin;
                std::size_t end;
            };

            std::vector<normalized_range> invokes;
            std::size_t                   pos = 0;
            while (true) {
                auto const invoke = normalized.find("<invoke", pos);
                if (invoke == std::string::npos) {
                    break;
                }
                auto const open_end = normalized.find('>', invoke);
                if (open_end == std::string::npos) {
                    break;
                }
                auto const close = normalized.find("</invoke>", open_end + 1);
                if (close == std::string::npos) {
                    break;
                }
                invokes.push_back({.begin = invoke, .end = close + 9});
                pos = close + 9;
            }
            if (invokes.empty()) {
                return {};
            }

            std::vector<std::pair<std::size_t, std::size_t>> spans;
            spans.reserve(invokes.size());
            for (auto const& range : invokes) {
                spans.emplace_back(origin[range.begin], origin[range.end - 1] + 1);
            }

            // A wrapper (`<calls>`, `<tool_calls>`, `<function_calls>`) that
            // contains only invoke markup is part of the call, not prose.
            constexpr std::array<std::string_view, 3> wrapper_names{"calls", "tool_calls", "function_calls"};
            for (auto const name : wrapper_names) {
                std::string const open      = "<" + std::string(name) + ">";
                std::string const close_tag = "</" + std::string(name) + ">";
                std::size_t       p         = 0;
                while (true) {
                    auto const open_at = normalized.find(open, p);
                    if (open_at == std::string::npos) {
                        break;
                    }
                    auto const close_at = normalized.find(close_tag, open_at + open.size());
                    if (close_at == std::string::npos) {
                        break;
                    }
                    std::size_t cursor     = open_at + open.size();
                    bool        only_calls = true;
                    bool        has_invoke = false;
                    for (auto const& range : invokes) {
                        if (range.end <= cursor || range.begin >= close_at) {
                            continue;
                        }
                        if (range.begin < cursor || range.end > close_at) {
                            only_calls = false;
                            break;
                        }
                        for (std::size_t k = cursor; k < range.begin; ++k) {
                            if (std::isspace(static_cast<std::uint8_t>(normalized[k])) == 0) {
                                only_calls = false;
                                break;
                            }
                        }
                        if (!only_calls) {
                            break;
                        }
                        has_invoke = true;
                        cursor     = range.end;
                    }
                    if (only_calls && has_invoke) {
                        for (std::size_t k = cursor; k < close_at; ++k) {
                            if (std::isspace(static_cast<std::uint8_t>(normalized[k])) == 0) {
                                only_calls = false;
                                break;
                            }
                        }
                    }
                    if (only_calls && has_invoke) {
                        spans.emplace_back(origin[open_at], origin[close_at + close_tag.size() - 1] + 1);
                    }
                    p = close_at + close_tag.size();
                }
            }
            return spans;
        }

        // Text calls have no provider id, so give each a deterministic one. The
        // native transport uses the provider's id; both end up in `call.id`, so
        // the loop and any later persistence treat the two shapes the same.
        void assign_ids(std::vector<call>& calls) {
            for (std::size_t index = 0; index < calls.size(); ++index) {
                if (calls[index].id.empty()) {
                    calls[index].id = "call_" + std::to_string(index);
                }
            }
        }

    } // namespace

    std::vector<call> extract(std::string_view text) {
        std::vector<call> calls;

        // A bare JSON document (the whole answer is one call or an array of them).
        if (
          auto const parsed = nlohmann::json::parse(repair_json_escapes(text), nullptr, false); !parsed.is_discarded())
        {
            append_call(calls, parsed, text, call_source::text_json);
            if (!calls.empty()) {
                dedupe(calls);
                assign_ids(calls);
                return calls;
            }
        }

        // DeepSeek's inline DSML markup (also the Anthropic-style `<invoke>` form).
        if (auto markup = parse_dsml(text); !markup.empty()) {
            dedupe(markup);
            assign_ids(markup);
            return markup;
        }

        // Otherwise every fenced block: `json`-tagged or untagged. A block that is
        // valid JSON without a `tool` key contributes nothing.
        std::string const lined = break_inline_fences(text);
        for (auto const& block : extract::parse_document(lined, "")) {
            if (block.kind != "code") {
                continue;
            }
            if (!block.lang.empty() && block.lang != "json") {
                continue;
            }
            auto const parsed = nlohmann::json::parse(repair_json_escapes(block.body), nullptr, false);
            if (parsed.is_discarded()) {
                continue;
            }
            append_call(calls, parsed, block.body, call_source::text_fence);
        }

        // A planner sometimes writes several calls as bare JSON objects separated
        // by prose or newlines instead of fencing them. Only scan when no fenced
        // call was found, so a call inside a fence is not counted twice. A parsed
        // object is skipped whole: its nested `input` is not a call of its own.
        if (calls.empty()) {
            for (std::size_t at = text.find('{'); at != std::string_view::npos; at = text.find('{', at)) {
                auto const end = object_end(text, at);
                if (!end) {
                    ++at;
                    continue;
                }
                std::string_view const slice  = text.substr(at, *end - at);
                auto const             parsed = nlohmann::json::parse(repair_json_escapes(slice), nullptr, false);
                if (parsed.is_discarded()) {
                    ++at;
                    continue;
                }
                append_call(calls, parsed, slice, call_source::text_json);
                at = *end;
            }
        }
        dedupe(calls);
        assign_ids(calls);
        return calls;
    }

    std::vector<std::string> to_argv(call const& value) {
        auto const* desc = find_tool(value.name);
        if (desc == nullptr) {
            throw usage_error{std::format("unknown tool '{}'\n", value.name)};
        }
        if (!desc->input) {
            throw usage_error{std::format("'{}' is not a callable tool (it declares no input schema)\n", value.name)};
        }
        return schema::parse(*desc->input, value.input);
    }

    void take_annotation(call& value) {
        if (!value.input.is_object()) {
            return;
        }
        auto const it = value.input.find("_description");
        if (it == value.input.end()) {
            return;
        }
        if (it->is_string()) {
            value.description = it->get<std::string>();
        }
        value.input.erase(it);
    }

    std::string describe(std::string_view name, nlohmann::json const& input) {
        std::string out(name);

        std::string detail;
        if (auto const command = input.find("command"); command != input.end()) {
            detail = join_command(*command);
        }
        if (detail.empty()) {
            detail = string_at(input, "pattern");
            if (!detail.empty()) {
                detail = "\"" + detail + "\"";
            }
        }
        if (detail.empty()) {
            detail = string_at(input, "path");
        }
        if (detail.empty()) {
            detail = string_at(input, "file");
        }
        if (detail.empty()) {
            detail = string_at(input, "target");
        }
        if (!detail.empty()) {
            constexpr std::size_t kDetailLimit  = 80;
            out                                += ' ';
            out                                += clip(std::move(detail), kDetailLimit);
        }

        // Only read/edit take a line range; `head` on grep/glob/cli is a match or
        // output limit, not a line span.
        if (name == "read") {
            auto const head = [&input] {
                if (auto const value = integer_at(input, "head")) {
                    return value;
                }
                return integer_at(input, "limit");
            };
            if (auto const offset = integer_at(input, "offset")) {
                auto const count  = head();
                out              += " (" + std::to_string(*offset);
                if (count && *count > 0) {
                    out += "-" + std::to_string(*offset + *count - 1);
                }
                out += ')';
            } else if (auto const count = head(); count && *count > 0) {
                out += " (1-" + std::to_string(*count) + ")";
            }
        } else if (name == "edit") {
            if (auto const line = integer_at(input, "line")) {
                out += " (" + std::to_string(*line);
                if (auto const end = integer_at(input, "end"); end && *end != *line) {
                    out += "-" + std::to_string(*end);
                }
                out += ')';
            }
        }
        return out;
    }

    std::string describe(call const& value, bool const include_description) {
        if (include_description && !value.description.empty()) {
            std::string out(value.name);
            out                      += ' ';
            out                      += value.description;
            std::string const detail  = describe(value.name, value.input);
            auto const        space   = detail.find(' ');
            if (space != std::string::npos) {
                out += " \xE2\x80\x94 ";
                out += detail.substr(space + 1);
            }
            return out;
        }
        return describe(value.name, value.input);
    }

    std::vector<std::string> input_strings(nlohmann::json const& input, std::string_view key) {
        std::vector<std::string> values;
        auto const               it = input.find(std::string(key));
        if (it == input.end()) {
            return values;
        }
        if (it->is_string()) {
            values.push_back(it->get<std::string>());
        } else if (it->is_array()) {
            for (auto const& item : *it) {
                if (item.is_string()) {
                    values.push_back(item.get<std::string>());
                }
            }
        }
        return values;
    }

    std::string format_result(call const& value, std::string_view output, int exit_code, bool ok) {
        // Keep this block small: it is replayed into the model's context on every
        // later turn. The model already knows the call it made, so echoing the
        // input and a redundant "Status: ok" only burns tokens. A failure is the
        // one case worth marking, and the error body carries the detail.
        std::string out = "### Tool: " + value.name;
        if (!ok) {
            out += std::format(" (failed, exit {})", exit_code);
        }
        out += '\n';
        if (!output.empty()) {
            out += output;
            if (!out.ends_with('\n')) {
                out += '\n';
            }
        }
        return out;
    }

    std::string replace_calls(std::string_view text, std::string_view results) {
        auto const calls = extract(text);
        if (calls.empty()) {
            if (results.empty()) {
                return std::string(text);
            }
            std::string out;
            text::append_block(out, text);
            text::append_block(out, results);
            return out;
        }

        struct span {
            std::size_t begin;
            std::size_t end;
        };

        std::vector<span> spans;

        auto const fence_marker = [](std::string_view line) -> char {
            auto const trimmed = text::lstrip_view(line);
            if (trimmed.size() < 3) {
                return '\0';
            }
            char const marker = trimmed.front();
            if (marker != '`' && marker != '~') {
                return '\0';
            }
            if (trimmed[1] != marker || trimmed[2] != marker) {
                return '\0';
            }
            return marker;
        };

        // Fenced blocks whose body carries at least one call.
        std::size_t pos = 0;
        while (pos < text.size()) {
            auto const newline  = text.find('\n', pos);
            auto const line_end = newline == std::string_view::npos ? text.size() : newline;
            char const marker   = fence_marker(text.substr(pos, line_end - pos));
            if (marker == '\0') {
                pos = newline == std::string_view::npos ? text.size() : newline + 1;
                continue;
            }
            std::size_t       cursor      = newline == std::string_view::npos ? text.size() : newline + 1;
            std::size_t const body_start  = cursor;
            std::size_t       close_start = text.size();
            std::size_t       close_end   = text.size();
            while (cursor < text.size()) {
                auto const inner_nl  = text.find('\n', cursor);
                auto const inner_end = inner_nl == std::string_view::npos ? text.size() : inner_nl;
                if (fence_marker(text.substr(cursor, inner_end - cursor)) == marker) {
                    close_start = cursor;
                    close_end   = inner_nl == std::string_view::npos ? text.size() : inner_nl + 1;
                    break;
                }
                cursor = inner_nl == std::string_view::npos ? text.size() : inner_nl + 1;
            }
            if (!extract(text.substr(body_start, close_start - body_start)).empty()) {
                spans.push_back({.begin = pos, .end = close_end});
            }
            pos = close_end;
        }

        // DSML markup is normalized before parsing, so locate its spans against
        // the original answer explicitly (including full-width dialect tokens).
        for (auto const& range : dsml_call_spans(text)) {
            spans.push_back({.begin = range.first, .end = range.second});
        }

        // Bare JSON or inline markup: remove each call's own block text.
        if (spans.empty()) {
            for (auto const& call : calls) {
                if (call.block.empty()) {
                    continue;
                }
                if (auto const at = text.find(call.block); at != std::string_view::npos) {
                    spans.push_back({.begin = at, .end = at + call.block.size()});
                }
            }
        }

        if (spans.empty()) {
            std::string out;
            auto const  trimmed = text::lstrip_view(text);
            bool const  whole =
              !trimmed.empty() && (trimmed.front() == '{' || trimmed.front() == '[' || trimmed.front() == '<');
            if (!whole) {
                text::append_block(out, text);
            }
            if (!results.empty()) {
                text::append_block(out, results);
            }
            return out;
        }

        std::sort(spans.begin(), spans.end(), [](span const& left, span const& right) {
            return left.begin < right.begin;
        });
        std::vector<span> merged;
        for (auto const& current : spans) {
            if (!merged.empty() && current.begin <= merged.back().end) {
                merged.back().end = std::max(merged.back().end, current.end);
            } else {
                merged.push_back(current);
            }
        }

        std::string out;
        text::append_block(out, text.substr(0, merged.front().begin));
        if (!results.empty()) {
            text::append_block(out, results);
        }
        std::size_t cursor = merged.front().end;
        for (std::size_t index = 1; index < merged.size(); ++index) {
            text::append_block(out, text.substr(cursor, merged[index].begin - cursor));
            cursor = merged[index].end;
        }
        text::append_block(out, text.substr(cursor));
        return out;
    }

} // namespace dana::tool_call
