#include "prompt_builder.hpp"

#include "../core/strings.hpp"
#include "../runtime/alias.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/tool_registry.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace dana::agents {

    namespace {

        std::vector<std::string> split_tools(std::string_view list) {
            std::vector<std::string> out;
            while (!list.empty()) {
                auto const comma = list.find(',');
                auto       name  = list.substr(0, comma);
                while (!name.empty() && name.front() == ' ') {
                    name.remove_prefix(1);
                }
                while (!name.empty() && name.back() == ' ') {
                    name.remove_suffix(1);
                }
                if (!name.empty()) {
                    out.emplace_back(name);
                }
                if (comma == std::string_view::npos) {
                    break;
                }
                list.remove_prefix(comma + 1);
            }
            return out;
        }

        std::string tool_names(std::span<tool_ref const> tools) {
            std::string out;
            for (auto const tool : tools) {
                if (!out.empty()) {
                    out.push_back(',');
                }
                out += tool.name();
            }
            return out;
        }

        std::vector<std::string>
        catalog_args(toolset const& tools, std::string_view tools_filter, std::string_view audience) {
            std::vector<std::string> args{"--for", std::string(audience)};
            if (!tools_filter.empty()) {
                args.emplace_back("--only");
                args.emplace_back(tools_filter);
                return args;
            }
            if (tools.only_active()) {
                args.emplace_back("--only");
                args.push_back(tool_names(tools.only()));
                return args;
            }
            if (!tools.exclude().empty()) {
                args.emplace_back("--exclude");
                args.push_back(tool_names(tools.exclude()));
            }
            return args;
        }

    } // namespace

    toolset effective_toolset(toolset value, bool const read_only, std::string_view const tools_filter) {
        if (read_only) {
            value.set_access(value.access_of() & ~(access::write | access::executable));
        }
        if (!tools_filter.empty()) {
            std::vector<tool_ref> only;
            for (auto const& name : split_tools(tools_filter)) {
                if (auto const tool = find_tool(name)) {
                    only.push_back(tool);
                }
            }
            value.set_only(std::move(only));
            value.clear_exclude();
        }
        return value;
    }

    std::string build_chat_catalog(basic_context const& v, toolset const& tools, std::string_view const tools_filter) {
        auto const               args = catalog_args(tools, tools_filter, "chat");
        text::string_views const views(args);
        return run_sub_tool(v, "tools", views).out();
    }

    std::vector<nlohmann::json>
    build_native_tools(basic_context const& v, toolset const& tools, std::string_view const tools_filter) {
        auto const               args = catalog_args(tools, tools_filter, "native");
        text::string_views const views(args);
        auto const               catalog = run_sub_tool(v, "tools", views).out();
        nlohmann::json           parsed  = nlohmann::json::parse(catalog, nullptr, false);
        if (parsed.is_discarded() || !parsed.is_array()) {
            throw soft_error{"agent: could not build the native tool catalog\n"};
        }
        std::vector<nlohmann::json> out;
        out.reserve(parsed.size());
        for (auto& tool : parsed) {
            out.push_back(std::move(tool));
        }
        return out;
    }

    std::string catalog_fingerprint(std::string_view catalog) {
        std::uint64_t hash = 1'469'598'103'934'665'603ULL;
        for (char const byte : catalog) {
            hash ^= static_cast<std::uint8_t>(byte);
            hash *= 1'099'511'628'211ULL;
        }
        return std::format("{:016x}", hash);
    }

    namespace {

        bool model_contains(std::string_view model, std::string_view needle) {
            std::string lower;
            lower.reserve(model.size());
            for (char const value : model) {
                lower.push_back(static_cast<char>(std::tolower(static_cast<std::uint8_t>(value))));
            }
            return lower.contains(needle);
        }

        // A small family-specific appendix. The shared preamble carries the
        // behavior; this only tunes tone for the model that will read it.
        std::string_view model_appendix(std::string_view model) {
            if (model.empty()) {
                return {};
            }
            if (model_contains(model, "claude") || model_contains(model, "anthropic")) {
                return "\n# Tone\n"
                       "- Be concise, direct, and to the point. Avoid preachy refusals; offer a\n"
                       "  helpful alternative in one or two sentences when you cannot help.\n"
                       "- Do not use emojis unless the user explicitly asks.\n";
            }
            if (model_contains(model, "gpt-5") || model_contains(model, "gpt-6") || model_contains(model, "o3") ||
                model_contains(model, "o4"))
            {
                return "\n# Final answer\n"
                       "- Treat the final answer as the user's first look at the work: make it\n"
                       "  self-contained, lead with the outcome, and mention assumptions or flaws.\n";
            }
            if (model_contains(model, "kimi") || model_contains(model, "meta") || model_contains(model, "llama")) {
                return "\n# Style\n"
                       "- Keep responses short and scannable. Prefer short paragraphs over long\n"
                       "  lists unless the content is genuinely list-shaped.\n";
            }
            return {};
        }

        // Append each visible tool's own guidance, in catalog order. A tool that
        // needs no prompt text leaves `guidance_fn` null; a tool that is not
        // available in this session contributes nothing.
        void append_tool_guidance(std::string& out, toolset const& tools, catalog_context const& ctx) {
            for (auto const name : list_tool_names()) {
                auto const* desc = ::dana::find_tool(name);
                if (desc == nullptr || desc->guidance_fn == nullptr) {
                    continue;
                }
                if (!tools.visible(tool_ref{desc})) {
                    continue;
                }
                if (desc->tool_available_fn != nullptr && !desc->tool_available_fn(ctx)) {
                    continue;
                }
                auto const text = desc->guidance_fn(ctx);
                if (text.empty()) {
                    continue;
                }
                out += '\n';
                out += text;
                if (!out.ends_with('\n')) {
                    out += '\n';
                }
            }
        }

        std::string agent_system_raw(
          basic_context const& v,
          toolset const&       tools,
          alias::table const&  aliases,
          bool                 native,
          std::string_view     instructions,
          std::string_view     model,
          bool                 agents) {
            std::string out;
            out += "# Agent\n\n";
            out += instructions;
            out += model_appendix(model);
            out += '\n';

            out += alias::workspace_header(v.env().working_dir, v.env().git_root, aliases);
            out += "\nRules:\n";
            out += "- Read a file before you change it; use `read`, `grep` and `glob` to find things.\n";
            if (native) {
                out += "- Run independent tool calls in parallel; they run at the same time, so they\n";
                out += "  cannot depend on each other. Split dependent calls into separate steps.\n";
            } else {
                out += "- Batch independent calls into one answer; split them only when one depends on another.\n";
                out += "- Put several calls in one block as a `calls` array; a later item may omit `tool`\n";
                out += "  and `path`/`file` to reuse the previous call's.\n";
            }
            out += "- Never guess a file's contents.\n";
            if (!aliases.empty()) {
                out += "- The working directory is shown as a placeholder path (for example\n";
                out += "  `/prompt-ws-…`). It is not a real directory: the tools below translate it to\n";
                out += "  the real workspace. Pass paths exactly as shown to `read`/`grep`/`glob`/`edit`.\n";
            }
            out += "- Use ONLY the tools provided. Do not use any built-in code interpreter, Python\n";
            out += "  sandbox, browser, or file tool: they run elsewhere and cannot see this\n";
            out += "  workspace, so they will always report that the files do not exist. If a tool\n";
            out += "  result surprises you, call `glob` or `read` instead of giving up.\n";
            out += "- Do not produce a report, PDF, Word document, canvas, or summary instead of\n";
            out += "  doing the work. When the task says to edit, make the edit with `edit` (or\n";
            out += "  `write`) and then say what changed.\n";
            out += "- To run a build, test, or git command, use the `cli` tool; it runs in this\n";
            out += "  workspace. Never claim a tool is unavailable before trying it.\n";
            out += "- The files quoted in the task are a snapshot for reference. The authoritative\n";
            out += "  files are on disk: always `read` a file before you `edit` it. A `--line`\n";
            out += "  edit without `expect` (or `old`) is refused unless the file was read just\n";
            out += "  before it; pass `expect`/`old` for a self-validating edit, or read again.\n";
            catalog_context const tool_ctx{
              .session_id = {},
              .workspace  = v.env().working_dir.string(),
              .prior      = &v.prior(),
              .chain      = &v,
              .granted    = v.granted(),
            };
            append_tool_guidance(out, tools, tool_ctx);
            if (agents && !v.env().git_root.empty()) {
                auto const agents_block = run_sub_tool(v, "agents", {});
                text::append_block(out, agents_block.out());
            }
            return out;
        }

        std::string agent_user_raw(
          basic_context const& v,
          toolset const&       tools,
          bool                 native,
          std::string const&   catalog,
          bool                 include_setup,
          bool                 include_catalog) {
            std::string out;
            if (!native && include_catalog) {
                if (!include_setup) {
                    out += "## Tools (updated)\n\n";
                }
                text::append_block(out, catalog);
            }

            out += "\n# Task\n\n";
            out += v.text();
            out += "\n\n";
            if (tools.can_edit()) {
                out += "This session HAS the edit, write and cli tools. Apply the requested\n";
                out += "changes directly to the files named in the task; do not answer with only\n";
                out += "an explanation, a patch, or a report.\n";
            } else {
                out += "This session has NO editing tools. Explain the issues and provide patches\n";
                out += "instead of trying to edit files.\n";
            }
            if (!native) {
                out += "To act, reply with a fenced ```json tool call using ONLY the tools listed\n";
                out += "above. Do not use a built-in interpreter or sandbox.\n";
            }
            return out;
        }

    } // namespace

    std::string build_agent_system(
      basic_context const& v,
      toolset const&       tools,
      alias::table const&  aliases,
      bool                 native,
      std::string_view     instructions,
      std::string_view     model,
      bool                 agents) {
        return aliases.hide(agent_system_raw(v, tools, aliases, native, instructions, model, agents));
    }

    std::string build_agent_user(
      basic_context const& v,
      toolset const&       tools,
      alias::table const&  aliases,
      bool                 native,
      std::string const&   catalog,
      bool                 include_setup,
      bool                 include_catalog) {
        return aliases.hide(agent_user_raw(v, tools, native, catalog, include_setup, include_catalog));
    }

    std::string build_agent_message(
      basic_context const& v,
      toolset const&       tools,
      alias::table const&  aliases,
      bool                 native,
      std::string const&   catalog,
      bool                 include_setup,
      bool                 include_catalog,
      std::string_view     instructions,
      std::string_view     model,
      bool                 agents) {
        std::string out;
        if (include_setup) {
            out += agent_system_raw(v, tools, aliases, native, instructions, model, agents);
        }
        out += agent_user_raw(v, tools, native, catalog, include_setup, include_catalog);
        return aliases.hide(out);
    }

    prompt_parts build_prompt(prompt_input const& input) {
        prompt_parts parts;
        if (input.include_setup) {
            parts.system = input.aliases.hide(agent_system_raw(
              input.chain,
              input.tools,
              input.aliases,
              input.native,
              input.instructions,
              input.model,
              input.agents));
        }
        parts.user = input.aliases.hide(agent_user_raw(
          input.chain,
          input.tools,
          input.native,
          input.catalog,
          input.include_setup,
          input.include_catalog));
        return parts;
    }

    std::string build_resume_message(
      basic_context const& v,
      toolset const&       tools,
      alias::table const&  aliases,
      bool                 native,
      std::string const&   catalog,
      bool                 catalog_changed,
      std::string_view     instructions,
      std::string_view     model,
      bool                 agents) {
        prompt_input const input{
          .chain           = v,
          .tools           = tools,
          .aliases         = aliases,
          .native          = native,
          .catalog         = catalog,
          .include_setup   = false,
          .include_catalog = !native && catalog_changed,
          .instructions    = instructions,
          .model           = model,
          .agents          = agents,
        };
        auto const parts = build_prompt(input);
        return parts.system + parts.user;
    }

} // namespace dana::agents
