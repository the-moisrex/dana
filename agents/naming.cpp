#include "naming.hpp"

#include "../ai/providers/registry.hpp"
#include "../runtime/tool_registry.hpp"
#include "agent.hpp"
#include "dispatch.hpp"

#include <cstdlib>
#include <deque>
#include <ostream>
#include <print>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::agents {

    namespace {

        // A deque never invalidates the strings already handed to the registry.
        std::deque<std::string>& name_store() {
            static std::deque<std::string> store;
            return store;
        }

        std::string_view intern(std::string value) {
            return name_store().emplace_back(std::move(value));
        }

        // A generated name cannot render a per-name help (the descriptor carries
        // no instance data), so every one shares this summary of the agent
        // options. The bare `.ai.<provider>` name still shows the provider's own
        // options.
        void render_agent_help(std::ostream& out) {
            out << "Run an agent: the provider sends the chain context, the agent runs the\n"
                   "tool loop, and its answer becomes the next chain context.\n\n"
                   "Name: .ai.<provider>.<agent> or .chat.<provider>.<agent>. The agent\n"
                   "defaults to `plain` (one turn, no tools). The bare `.ai.<provider>`\n"
                   "prompt shows that provider's own options.\n\n"
                   "Agent options:\n"
                   "  --agent NAME             Override the agent from the name\n"
                   "  --provider NAME          Override the provider from the name\n"
                   "  --max-turns N            Stop after N turns (0 = unlimited)\n"
                   "  --max-calls N            Per-turn tool-call cap\n"
                   "  --tools LIST             Restrict the advertised tools\n"
                   "  --verify COMMAND         Run a verification command after edits\n"
                   "  --fallback-model NAME    Retry with this model when tools are ignored\n"
                   "  --print-prompt           Print the first message instead of sending it\n"
                   "  --transcript             Return the whole loop instead of the last answer\n"
                   "  --show-tools             Print every tool result\n"
                   "  --no-tools               Hide tool results\n"
                   "  --yes                    Skip the policy prompt\n"
                   "  --read-only              Exclude edit/write/cli/run\n"
                   "  --mcp, --mcp-server NAME Connect MCP servers\n";
        }

        bool registered = false;

        void add(std::string const& name, std::string const& summary) {
            register_tool(tool_descriptor{
              .name           = intern(name),
              .summary        = intern(summary),
              .execute_fn     = &::dana::execute_agent_prompt,
              .render_help_fn = &render_agent_help,
              .role           = chain_role::sink,
              .category       = tool_category::ai,
            });
        }

        std::string strip_api(std::string_view name) {
            constexpr std::string_view suffix = "-api";
            if (name.ends_with(suffix)) {
                name.remove_suffix(suffix.size());
            }
            return std::string(name);
        }

        // `.ai.<token>` is resolved by guessing whether the token is a provider
        // or an agent, so the two namespaces must not overlap. A collision is a
        // programming error: abort with a message a developer can act on.
        void validate_agent_names() {
            for (auto const& value : list_agents()) {
                for (auto const& provider : ai::all_providers()) {
                    auto const& info = provider->info();
                    if (value.name == info.name || value.name == strip_api(info.name)) {
                        std::println(stderr,
                                     "prompt: agent '{}' collides with provider '{}'; rename one of them",
                                     value.name,
                                     info.name);
                        std::abort();
                    }
                }
            }
        }

    } // namespace

    agent_prompt_name parse_agent_prompt(std::string_view name) {
        agent_prompt_name out;
        auto const        dot = name.find('.');
        if (dot == std::string_view::npos) {
            out.agent = std::string(name);
            return out;
        }
        out.mode        = std::string(name.substr(0, dot));
        auto const rest = name.substr(dot + 1);
        auto const next = rest.find('.');
        if (next == std::string_view::npos) {
            // A known agent name means a providerless prompt; anything else is a
            // provider token with the default agent.
            if (find_agent_info(rest) != nullptr) {
                out.agent = std::string(rest);
            } else {
                out.provider = std::string(rest);
                out.agent    = "plain";
            }
            return out;
        }
        out.provider = std::string(rest.substr(0, next));
        out.agent    = std::string(rest.substr(next + 1));
        if (out.agent.empty()) {
            out.agent = "plain";
        }
        return out;
    }

    void register_agent_prompts() {
        // todo: optimize this, too many allocations
        if (registered) {
            return;
        }
        registered = true;

        validate_agent_names();
        auto const agents = list_agents();
        for (auto const& provider : ai::all_providers()) {
            auto const&       info  = provider->info();
            auto const        token = strip_api(info.name);
            std::string const mode  = info.api ? "ai" : "chat";
            // The bare `<mode>.<token>` names stay with the static sink
            // registrations (they carry the provider help and completion); the
            // generated names add the agent suffix.
            for (auto const& value : agents) {
                add(mode + "." + token + "." + std::string(value.name),
                    std::string(value.description) + " via " + std::string(info.label) + ".");
            }
        }
        for (auto const& value : agents) {
            add("ai." + std::string(value.name), std::string(value.description) + " (API provider).");
            add("chat." + std::string(value.name), std::string(value.description) + " (web provider).");
        }
    }

} // namespace dana::agents
