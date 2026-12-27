#include "../runtime/basic_context.hpp"
#include "../runtime/catalog_context.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/schema.hpp"
#include "../runtime/schema_normalize.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_registry.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    namespace {

        enum struct [[nodiscard]] format : std::uint8_t {
            markdown,
            json,
            names,
        };

        enum struct [[nodiscard]] audience : std::uint8_t {
            human,
            chat,
            native,
        };

        struct [[nodiscard]] tools_options {
            format        how             = format::markdown;
            audience      who             = audience::human;
            bool          format_explicit = false;
            bool          compact         = false;
            bool          all_categories  = true;
            tool_category categories      = tool_category::none;
            // Prompt names to keep (empty = every name) and to drop. The agentic loop
            // uses these to hand the model a short, task-specific tool list.
            std::vector<std::string> only;
            std::vector<std::string> exclude;
        };

        std::optional<tool_category> parse_category(std::string_view const name) {
            if (name == "core") {
                return tool_category::core;
            }
            if (name == "ai") {
                return tool_category::ai;
            }
            if (name == "history") {
                return tool_category::history;
            }
            if (name == "catalog") {
                return tool_category::catalog;
            }
            if (name == "code") {
                return tool_category::code;
            }
            if (name == "git") {
                return tool_category::git;
            }
            if (name == "tse") {
                return tool_category::tse;
            }
            if (name == "mcp") {
                return tool_category::mcp;
            }
            if (name == "other") {
                return tool_category::other;
            }
            return std::nullopt;
        }

        void add_categories(tools_options& opts, std::string_view list) {
            if (list == "all") {
                opts.all_categories = true;
                opts.categories     = tool_category::none;
                return;
            }
            opts.all_categories = false;
            std::size_t begin   = 0;
            while (begin <= list.size()) {
                auto const end = list.find(',', begin);
                auto const part =
                  list.substr(begin, end == std::string_view::npos ? std::string_view::npos : end - begin);
                auto const category = parse_category(part);
                if (!category.has_value()) {
                    throw usage_error{"tools: unknown category '" + std::string(part) + "'\n"};
                }
                opts.categories |= *category;
                if (end == std::string_view::npos) {
                    break;
                }
                begin = end + 1;
            }
        }

        void add_names(std::vector<std::string>& into, std::string_view list) {
            std::size_t begin = 0;
            while (begin <= list.size()) {
                auto const end = list.find(',', begin);
                auto const part =
                  list.substr(begin, end == std::string_view::npos ? std::string_view::npos : end - begin);
                if (!part.empty()) {
                    into.emplace_back(part);
                }
                if (end == std::string_view::npos) {
                    break;
                }
                begin = end + 1;
            }
        }

        tools_options parse_args() {
            tools_options opts;
            for (std::size_t i = 0; i < context.args().size(); ++i) {
                std::string_view const arg = context.args()[i];
                if (arg == "--json") {
                    opts.how             = format::json;
                    opts.format_explicit = true;
                } else if (arg == "--markdown") {
                    opts.how             = format::markdown;
                    opts.format_explicit = true;
                } else if (arg == "--names") {
                    opts.how             = format::names;
                    opts.format_explicit = true;
                } else if (arg == "--format") {
                    if (++i >= context.args().size()) {
                        throw usage_error{"tools: --format needs markdown, json or names\n"};
                    }
                    std::string_view const value = context.args()[i];
                    if (value == "json") {
                        opts.how = format::json;
                    } else if (value == "markdown") {
                        opts.how = format::markdown;
                    } else if (value == "names") {
                        opts.how = format::names;
                    } else {
                        throw usage_error{"tools: unknown format '" + std::string(value) + "'\n"};
                    }
                    opts.format_explicit = true;
                } else if (arg.starts_with("--format=")) {
                    std::string_view const value = arg.substr(std::string_view{"--format="}.size());
                    if (value == "json") {
                        opts.how = format::json;
                    } else if (value == "markdown") {
                        opts.how = format::markdown;
                    } else if (value == "names") {
                        opts.how = format::names;
                    } else {
                        throw usage_error{"tools: unknown format '" + std::string(value) + "'\n"};
                    }
                    opts.format_explicit = true;
                } else if (arg == "--compact") {
                    opts.compact = true;
                } else if (arg == "--for") {
                    if (++i >= context.args().size()) {
                        throw usage_error{"tools: --for needs human, chat or native\n"};
                    }
                    std::string_view const value = context.args()[i];
                    if (value == "human") {
                        opts.who = audience::human;
                    } else if (value == "chat") {
                        opts.who = audience::chat;
                    } else if (value == "native") {
                        opts.who = audience::native;
                    } else {
                        throw usage_error{"tools: unknown audience '" + std::string(value) + "'\n"};
                    }
                } else if (arg == "--category") {
                    if (++i >= context.args().size()) {
                        throw usage_error{"tools: --category needs a name\n"};
                    }
                    add_categories(opts, context.args()[i]);
                } else if (arg.starts_with("--category=")) {
                    add_categories(opts, arg.substr(std::string_view{"--category="}.size()));
                } else if (arg == "--only") {
                    if (++i >= context.args().size()) {
                        throw usage_error{"tools: --only needs a name\n"};
                    }
                    add_names(opts.only, context.args()[i]);
                } else if (arg.starts_with("--only=")) {
                    add_names(opts.only, arg.substr(std::string_view{"--only="}.size()));
                } else if (arg == "--exclude") {
                    if (++i >= context.args().size()) {
                        throw usage_error{"tools: --exclude needs a name\n"};
                    }
                    add_names(opts.exclude, context.args()[i]);
                } else if (arg.starts_with("--exclude=")) {
                    add_names(opts.exclude, arg.substr(std::string_view{"--exclude="}.size()));
                } else {
                    throw usage_error{"tools: unknown option " + std::string(arg)};
                }
            }
            // The chat/native faces are machine-facing; an explicit --format
            // still wins for a human-readable preview.
            if (opts.who != audience::human && !opts.format_explicit) {
                opts.how = format::json;
            }
            return opts;
        }

        bool names_contain(text::string_views names, std::string_view wanted) {
            return std::ranges::any_of(names, [wanted](std::string_view name) {
                return name == wanted;
            });
        }

        bool selected(tools_options const&            opts,
                      tool_descriptor const&          desc,
                      catalog_context const&          ctx,
                      std::optional<std::string_view> extra,
                      std::optional<std::string_view> excluded) {
            // A capability grant is hard visibility, even with --only or an
            // explicit extra: catalog omission is not authorization.
            if (!covers(ctx.granted, desc.required)) {
                return false;
            }
            // Explicit exclusion always wins.
            if (names_contain(opts.exclude, desc.name)) {
                return false;
            }
            // A session's own catalog facts can drop a tool. Like a category
            // filter, this changes the catalog only; a direct call still goes
            // through policy.
            if (list_contains(excluded, desc.name)) {
                return false;
            }
            // Availability is a descriptor-declared property, not authorization.
            if (desc.tool_available_fn != nullptr && !desc.tool_available_fn(ctx)) {
                return false;
            }
            // An explicit allow-list is also a user decision, not automatic
            // omission.
            if (!opts.only.empty()) {
                return names_contain(opts.only, desc.name);
            }
            // A session can force a tool into the catalog (e.g. `.clang-tidy`
            // adds `clang-tidy`/`nolint`).
            if (list_contains(extra, desc.name)) {
                return true;
            }
            if (opts.all_categories) {
                return true;
            }
            return has_category(desc.category, opts.categories);
        }

        // The tool schema for one registered prompt: its declared schema when it has
        // one, otherwise a best-effort one derived from its own help text.
        schema::input input_for(tool_descriptor const& desc) {
            if (desc.input) {
                return *desc.input;
            }
            auto const help = desc.render_help_fn();
            return schema::from_help(help.view());
        }

        // The model-facing description: the context-dependent summary when a
        // prompt declares one, otherwise the tool-specific summary, then the
        // catalog summary.
        std::string tool_description(tool_descriptor const& desc, catalog_context const& ctx) {
            if (desc.tool_summary_fn != nullptr) {
                return desc.tool_summary_fn(ctx);
            }
            return std::string(desc.tool_summary.empty() ? desc.summary : desc.tool_summary);
        }

        nlohmann::ordered_json tool_object(tool_descriptor const& desc, catalog_context const& ctx) {
            if (!desc.remote_input_schema_json.empty()) {
                nlohmann::ordered_json obj{
                  {"name", desc.name},
                  {"description", tool_description(desc, ctx)},
                  {"input", schema_normalize::normalize(nlohmann::json::parse(desc.remote_input_schema_json))},
                  {"category", to_string(desc.category)},
                };
                return obj;
            }
            nlohmann::ordered_json obj = schema::to_json_value(desc.name, tool_description(desc, ctx), input_for(desc));
            obj["category"]            = to_string(desc.category);
            return obj;
        }

        // OpenAI-style function tool: {type, function:{name, description,
        // parameters}}. `parameters` is the same JSON Schema the chat catalog
        // advertises, without Dana's `x-*` metadata.
        nlohmann::ordered_json native_tool_object(tool_descriptor const& desc, catalog_context const& ctx) {
            if (!desc.remote_input_schema_json.empty()) {
                return nlohmann::ordered_json{
                  {"type", "function"},
                  {
                   "function", {
                      {"name", desc.name},
                      {"description", tool_description(desc, ctx)},
                      {"parameters", schema_normalize::normalize(nlohmann::json::parse(desc.remote_input_schema_json))},
                    }, },
                };
            }
            nlohmann::ordered_json const schema =
              schema::input_to_json(desc.name, tool_description(desc, ctx), input_for(desc));
            return nlohmann::ordered_json{
              {"type", "function"},
              {
               "function", {
                  {"name", schema.at("name")},
                  {"description", schema.at("description")},
                  {"parameters", schema.at("input")},
                }, },
            };
        }

        std::string_view render_chat_preamble() {
            return R"EOF(# Tools

Call a tool with a fenced ```json block:

{"tool": "<name>", "input": {<parameters>}}

Put several calls in ONE block as a `calls` array. They all run this turn and
you get every result back together, so batching saves round trips. A later
item may omit `tool` to reuse the previous tool, and `path`/`file` to reuse the
previous target:

```json
{"calls": [
  {"tool": "read", "file": ["src/a.cpp", "src/b.cpp"]},
  {"tool": "read", "file": "src/c.cpp", "head": 40}
]}
```

```json
{"calls": [
  {"tool": "edit", "path": "src/a.cpp", "line": 10, "new": "  return x;"},
  {"line": 20, "new": "  return y;"}
]}
```

`read` numbers every line. To change a few lines, use `edit` with `line`/`end`
and `new` instead of repeating the old text; add `expect` (a short prefix) to
guard against a stale snapshot. Split calls across turns only when one depends
on another's result.

After the calls run you will see a `### Tool: <name>` result for each; then
answer the user or call more tools. If no tool is needed, answer directly
without a tool block.

## Available tools

)EOF";
        }

        static node_task execute_tools() {
            tools_options const opts = parse_args();

            // The catalog decision context: the session's facts are the only dynamic
            // input (a session publishes `tool_extra` / `tool_exclude`, and a tool's
            // availability hook may read them).
            catalog_context const ctx{
              .session_id = {},
              .workspace  = context.env().working_dir.string(),
              .prior      = &context.prior(),
              .granted    = context.granted(),
            };
            auto const extra    = context.prior().get(fact_keys::tool_extra);
            auto const excluded = context.prior().get(fact_keys::tool_exclude);

            std::vector<tool_descriptor const*> prompts;
            auto const                          add_desc = [&](tool_descriptor const& desc) {
                if (!selected(opts, desc, ctx, extra, excluded)) {
                    return;
                }
                // The chat/native faces only advertise callable tools: a prompt
                // without an input schema cannot be executed from a JSON call.
                // An MCP tool carries its remote schema instead.
                if (opts.who != audience::human && !desc.input && desc.remote_input_schema_json.empty()) {
                    return;
                }
                prompts.push_back(&desc);
            };
            for (auto const& desc : all_tools()) {
                add_desc(desc);
            }
            for (auto const* desc : dynamic_tools()) {
                add_desc(*desc);
            }
            std::sort(prompts.begin(), prompts.end(), tool_descriptor_less);

            std::string out;
            if (opts.who == audience::chat) {
                out += render_chat_preamble();
            }

            if (opts.who == audience::native) {
                // The native transport sends this array as the request's `tools`.
                nlohmann::ordered_json array = nlohmann::ordered_json::array();
                for (auto const* desc : prompts) {
                    array.push_back(native_tool_object(*desc, ctx));
                }
                out += array.dump(-1);
                out += '\n';
            } else if (opts.how == format::json) {
                nlohmann::ordered_json array = nlohmann::ordered_json::array();
                for (auto const* desc : prompts) {
                    array.push_back(tool_object(*desc, ctx));
                }
                // The chat catalog is machine-facing: one compact line, no indentation.
                // A human preview (`prompt tools --format json`) stays pretty-printed.
                out += array.dump(opts.who == audience::chat ? -1 : 2);
                out += '\n';
            } else if (opts.how == format::names) {
                for (auto const* desc : prompts) {
                    out += desc->name;
                    out += '\n';
                }
            } else if (opts.compact) {
                for (auto const* desc : prompts) {
                    out += desc->name;
                    out += " [";
                    out += to_string(desc->category);
                    out += "] ";
                    out += desc->summary;
                    out += '\n';
                }
            } else {
                for (auto const* desc : prompts) {
                    if (!desc->remote_input_schema_json.empty()) {
                        out += "## ";
                        out += desc->name;
                        out += "\n\n";
                        out += tool_description(*desc, ctx);
                        out += "\n\n";
                        out += desc->remote_input_schema_json;
                        out += "\n\n";
                        continue;
                    }
                    out += schema::to_markdown(desc->name, tool_description(*desc, ctx), input_for(*desc));
                    out += '\n';
                }
            }
            co_yield out;
        }

        constexpr std::string_view help_tools =
          R"HELP(Usage: prompt tools [--category NAME[,NAME...]] [--only NAME[,NAME...]]
                    [--exclude NAME[,NAME...]] [--compact]
                    [--for human|chat|native] [--format markdown|json|names]

Describe the prompt catalog as tool schemas, the way opencode describes its
tools to a model: a name, a one-line summary, typed options and operands. A
prompt that declares an input schema (`tool_descriptor::input`) is reported
exactly; every other prompt gets a schema derived from its own `Options:` help
block (catalog-only: it cannot be executed as a tool).

This is the machine-readable face of `.list`/`.list.tools`, and the catalog an
agentic chain reads before composing a `prompt ...` command or a JSON tool call.

Options:
  --category NAME[,NAME...]  Only these categories (default: all). Names: core,
                             ai, history, catalog, code, git, tse, mcp, other.
  --only NAME[,NAME...]      Only these prompt names (default: all)
  --exclude NAME[,NAME...]   Drop these prompt names
  --compact                  One line per prompt: name [category] summary
  --for human                Descriptions only (default)
  --for chat                 Callable tools plus the JSON calling protocol
  --for native               Callable tools as OpenAI function definitions
  --format markdown          Human/AI-readable descriptions (default)
  --format json              A JSON array of tool objects
  --format names             Just the prompt names, one per line
  -h, --help                 Show this help message

Examples:
  prompt tools --compact --category core
  prompt tools --for chat --category core,code
  prompt tools --json --category tse | jq '.[].name'
  prompt tools --names | prompt .extract

See also: `.list` (short descriptions), `.list.tools` (full help),
`.tools.run` (execute the tool calls in an AI answer), and `.compress.list`.

)HELP";
    } // namespace

    DANA_TOOL({
      .name           = "tools",
      .summary        = "Describe the prompt catalog as tool schemas (markdown, JSON Schema or names).",
      .render_help_fn = help_tools | dana::as_help,
      .step_fn        = &execute_tools,
      .category       = dana::tool_category::catalog,
    });

} // namespace dana
