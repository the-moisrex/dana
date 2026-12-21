#include "agent_flags.hpp"

#include "../ai/providers/registry.hpp"
#include "../core/state.hpp"
#include "../runtime/ask_bridge.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/signals.hpp"
#include "../runtime/terminal.hpp"
#include "nodes.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

namespace dana::agents {

    namespace {

        struct flag_match {
            bool             hit = false;
            std::string_view value;
        };

        flag_match match_flag(std::string_view arg, std::string_view flag) {
            if (arg == flag) {
                return {.hit = true, .value = {}};
            }
            if (arg.size() > flag.size() && arg.starts_with(flag) && arg[flag.size()] == '=') {
                return {.hit = true, .value = arg.substr(flag.size() + 1)};
            }
            return {};
        }

        std::size_t parse_positive(std::string_view flag, std::string_view text) {
            std::size_t value    = 0;
            auto const [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (ec != std::errc{} || ptr != text.data() + text.size() || value == 0) {
                throw usage_error{"ai.agent: " + std::string(flag) + " needs a positive number\n"};
            }
            return value;
        }

        std::size_t parse_non_negative(std::string_view flag, std::string_view text) {
            std::size_t value    = 0;
            auto const [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (ec != std::errc{} || ptr != text.data() + text.size()) {
                throw usage_error{"ai.agent: " + std::string(flag) + " needs a non-negative number\n"};
            }
            return value;
        }

        std::string canonical_for_mode(agent_mode const mode, std::string_view const name) {
            if (name.starts_with("ai.") || name.starts_with("chat.")) {
                if (auto const canonical = ai::canonical_provider(name); canonical) {
                    return *canonical;
                }
            }
            std::string const qualified = std::string(to_string(mode)) + "." + std::string(name);
            if (auto const canonical = ai::canonical_provider(qualified); canonical) {
                return *canonical;
            }
            return std::string(name);
        }

    } // namespace

    std::optional<std::string> last_ai_provider(bool const global) {
        std::string const key = global ? std::string{"ai/last/global"}
                                       : std::string{"ai/last/terminal/"} + terminal::scope(terminal::current());
        std::string       error;
        auto              value = state::kv_get(key, error);
        if (!value || value->empty()) {
            return std::nullopt;
        }
        return value;
    }

    bool legacy_external_tool_forced() {
        char const* const forced = std::getenv("PROMPT_AI_TOOL");
        return forced != nullptr && *forced != '\0' && std::string_view(forced) != "0";
    }

    bool activate_agent(std::string_view const name) {
        std::string previous;
        if (char const* active = std::getenv(kActiveAgentEnv); active != nullptr) {
            previous = active;
        }
        std::string const value(name);
        ::setenv(kActiveAgentEnv, value.c_str(), 1);
        return value != previous;
    }

    agent_flags parse_agent_flags(basic_context const& ctx) {
        auto const  parsed = parse_agent_prompt(ctx.name());
        agent_flags flags;
        flags.mode     = parsed.mode;
        flags.provider = parsed.provider.empty() ? std::string{} : canonical_for_mode(parsed.mode, parsed.provider);

        auto const  args = ctx.args();
        std::size_t i    = 0;
        if (flags.provider.empty() && !args.empty()) {
            std::string_view const first = args[0];
            if (!first.empty() && first.front() != '-' && ai::canonical_provider(first)) {
                flags.provider = canonical_for_mode(parsed.mode, first);
                i              = 1;
            }
        }

        auto take_value = [&](std::string_view flag) -> std::string_view {
            if (i + 1 >= args.size()) {
                throw usage_error{"ai.agent: " + std::string(flag) + " needs a value\n"};
            }
            return args[++i];
        };

        for (; i < args.size(); ++i) {
            std::string_view const arg         = args[i];
            auto                   match_value = [&](std::string_view flag) -> std::optional<std::string_view> {
                auto const m = match_flag(arg, flag);
                if (!m.hit) {
                    return std::nullopt;
                }
                return m.value.empty() ? take_value(flag) : m.value;
            };

            if (auto value = match_value("--max-turns")) {
                flags.max_turns     = static_cast<int>(parse_non_negative("--max-turns", *value));
                flags.max_turns_set = true;
                continue;
            }
            if (auto value = match_value("--max-calls")) {
                flags.max_calls_per_turn = parse_positive("--max-calls", *value);
                continue;
            }
            if (auto value = match_value("--tool-head")) {
                flags.tool_head_lines = parse_positive("--tool-head", *value);
                continue;
            }
            if (auto value = match_value("--tool-bytes")) {
                flags.tool_max_bytes = parse_positive("--tool-bytes", *value);
                continue;
            }
            if (auto value = match_value("--context-tokens")) {
                flags.context_tokens = parse_positive("--context-tokens", *value);
                continue;
            }
            if (auto value = match_value("--reserve-tokens")) {
                flags.reserved_completion = parse_positive("--reserve-tokens", *value);
                continue;
            }
            if (auto value = match_value("--tool-preview")) {
                flags.tool_preview = parse_positive("--tool-preview", *value);
                continue;
            }
            if (auto value = match_value("--verify")) {
                flags.verify_command = std::string(*value);
                continue;
            }
            if (auto value = match_value("--tools")) {
                flags.tools = std::string(*value);
                continue;
            }
            if (auto value = match_value("--agent")) {
                flags.agent = std::string(*value);
                continue;
            }
            if (auto value = match_value("--provider")) {
                flags.provider = std::string(*value);
                continue;
            }
            if (auto value = match_value("--fallback-model")) {
                flags.fallback_model = std::string(*value);
                continue;
            }
            if (auto value = match_value("--mcp-server")) {
                flags.mcp = true;
                flags.mcp_servers.emplace_back(*value);
                continue;
            }
            if (arg == "--mcp") {
                flags.mcp = true;
                continue;
            }
            if (arg == "--read-only") {
                flags.read_only = true;
            } else if (arg == "--agents") {
                flags.agents = true;
            } else if (arg == "--real-paths") {
                flags.real_paths = true;
            } else if (arg == "--show-tools") {
                flags.show_tools = true;
            } else if (arg == "--no-tools") {
                flags.no_tools = true;
            } else if (arg == "--transcript") {
                flags.transcript = true;
            } else if (arg == "--yes") {
                flags.yes = true;
            } else if (arg == "--print-prompt") {
                flags.print_prompt = true;
            } else if (arg == "--any" || arg == "--global") {
                flags.any = true;
            } else if (arg != "--here") { // --here is the default
                flags.forward.emplace_back(arg);
            }
        }

        if (auto const prior = ctx.prior().get(fact_keys::focus)) {
            flags.focus = signals::parse_focus(*prior);
        }
        flags.explicit_model = std::ranges::any_of(flags.forward, [](std::string_view arg) {
            return arg == "-m" || arg == "--model" || arg.starts_with("--model=");
        });

        if (flags.agent.empty()) {
            if (parsed.agent_explicit) {
                flags.agent = std::string(parsed.agent);
            } else if (char const* active = std::getenv(kActiveAgentEnv); active != nullptr && *active != '\0') {
                flags.agent = active;
            } else {
                flags.agent = "plain";
            }
        }

        // Resolve a providerless `.chat.<agent>` / `.ai.<agent>` from the chain
        // facts or the last chat this terminal used.
        auto const mode_ok = [&](std::string_view name) {
            auto* const found = ai::find_provider(name);
            return found == nullptr || found->info().api == (parsed.mode == agent_mode::ai);
        };
        if (flags.provider.empty()) {
            if (auto const prior = ctx.prior().get(fact_keys::ai_provider); prior && *prior != "debate") {
                if (auto const canonical = ai::canonical_provider(*prior); canonical && mode_ok(*canonical)) {
                    flags.provider = *canonical;
                }
            }
        }
        if (flags.provider.empty()) {
            if (auto const last = last_ai_provider(flags.any); last && *last != "debate") {
                if (auto const canonical = ai::canonical_provider(*last); canonical && mode_ok(*canonical)) {
                    flags.provider = *canonical;
                }
            }
        }
        return flags;
    }

} // namespace dana::agents
