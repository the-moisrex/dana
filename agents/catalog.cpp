#include "catalog.hpp"

#include "../core/strings.hpp"
#include "../runtime/alias.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/prompt_registry.hpp"

#include <algorithm>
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

        std::vector<std::string>
        catalog_args(toolset const& tools, agent_config const& config, std::string_view audience) {
            std::vector<std::string> args{"--for", std::string(audience)};
            if (!config.tools.empty()) {
                args.emplace_back("--only");
                args.emplace_back(config.tools);
                return args;
            }
            if (!tools.only.empty()) {
                args.emplace_back("--only");
                args.push_back(text::join(tools.only, ","));
                return args;
            }
            if (!tools.exclude.empty()) {
                args.emplace_back("--exclude");
                args.push_back(text::join(tools.exclude, ","));
            }
            return args;
        }

    } // namespace

    toolset effective_toolset(toolset value, agent_config const& config) {
        if (config.read_only) {
            for (std::string_view const name : {"edit", "write", "cli", "run"}) {
                value.exclude_tool(name);
            }
        }
        if (!config.tools.empty()) {
            value.only = split_tools(config.tools);
            value.exclude.clear();
        }
        return value;
    }

    std::string build_chat_catalog(view const& v, toolset const& tools, agent_config const& config) {
        auto const               args = catalog_args(tools, config, "chat");
        text::string_views const views(args);
        return run_sub_prompt(v, "tools", views).out;
    }

    std::vector<nlohmann::json> build_native_tools(view const& v, toolset const& tools, agent_config const& config) {
        auto const               args = catalog_args(tools, config, "native");
        text::string_views const views(args);
        auto const               catalog = run_sub_prompt(v, "tools", views).out;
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
            hash ^= static_cast<unsigned char>(byte);
            hash *= 1'099'511'628'211ULL;
        }
        return std::format("{:016x}", hash);
    }

    namespace {

        std::string agent_system_raw(
          view const&         v,
          agent_config const& config,
          alias::table const& aliases,
          bool                native,
          std::string_view    instructions) {
            std::string out;
            out += "# Agent\n\n";
            out += instructions;
            out += "\n";

            out += alias::workspace_header(env_of(v).working_dir, env_of(v).git_root, aliases);
            out += "\nRules:\n";
            out += "- Read a file before you change it; use `read`, `grep` and `glob` to find things.\n";
            out += "- Use `edit` for a targeted change and `write` to create or replace a whole file.\n";
            out += "- `read` numbers every line. To change a few lines, call `edit` with `line`/`end`\n";
            out += "  and `new` (plus optional `expect`) instead of repeating the old text.\n";
            out += "- Use `cli` to run commands (build, tests, git).\n";
            if (native) {
                out += "- Batch independent calls in one response; split them only when one depends on another.\n";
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
            if (prior_of(v).get(keys::clang_tidy)) {
                out += "- This is a clang-tidy session: the `clang-tidy` tool re-runs the checks on the\n";
                out += "  files you name, and edited files are re-checked automatically after each\n";
                out += "  edit (only what changed is reported). Use the `nolint` tool to suppress a\n";
                out += "  check on a line instead of hand-editing the line.\n";
            }
            if (config.agents && !env_of(v).git_root.empty()) {
                auto const agents = run_sub_prompt(v, "agents", {});
                text::append_block(out, agents.out);
            }
            return out;
        }

        std::string agent_user_raw(
          view const&        v,
          toolset const&     tools,
          bool               native,
          std::string const& catalog,
          bool               include_setup,
          bool               include_catalog) {
            std::string out;
            if (!native && include_catalog) {
                if (!include_setup) {
                    out += "## Tools (updated)\n\n";
                }
                text::append_block(out, catalog);
            }

            out += "\n# Task\n\n";
            out += v.text;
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
      view const& v,
      toolset const& /*tools*/,
      agent_config const& config,
      alias::table const& aliases,
      bool                native,
      std::string_view    instructions) {
        return aliases.hide(agent_system_raw(v, config, aliases, native, instructions));
    }

    std::string build_agent_user(
      view const&         v,
      toolset const&      tools,
      alias::table const& aliases,
      bool                native,
      std::string const&  catalog,
      bool                include_setup,
      bool                include_catalog) {
        return aliases.hide(agent_user_raw(v, tools, native, catalog, include_setup, include_catalog));
    }

    std::string build_agent_message(
      view const&         v,
      toolset const&      tools,
      agent_config const& config,
      alias::table const& aliases,
      bool                native,
      std::string const&  catalog,
      bool                include_setup,
      bool                include_catalog,
      std::string_view    instructions) {
        std::string out;
        if (include_setup) {
            out += agent_system_raw(v, config, aliases, native, instructions);
        }
        out += agent_user_raw(v, tools, native, catalog, include_setup, include_catalog);
        return aliases.hide(out);
    }

} // namespace dana::agents
