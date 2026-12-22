#include "naming.hpp"

#include "../ai/providers/registry.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/tool_registry.hpp"
#include "nodes.hpp"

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

        void add(std::string name, std::string summary, node_fn fn) {
            register_tool(tool_descriptor{
              .name           = intern(std::move(name)),
              .summary        = intern(std::move(summary)),
              .render_help_fn = &render_agent_help,
              .step_fn        = fn,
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
            for (auto const& value : agent_nodes()) {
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
            out.agent          = name;
            out.agent_explicit = true;
            return out;
        }
        out.mode        = name.substr(0, dot) == "chat" ? agent_mode::chat : agent_mode::ai;
        auto const rest = name.substr(dot + 1);
        auto const next = rest.find('.');
        if (next == std::string_view::npos) {
            // A known agent name means a providerless prompt; anything else is a
            // provider token with the agent omitted (resolved by the session).
            if (find_agent_node(rest) != nullptr) {
                out.agent          = rest;
                out.agent_explicit = true;
            } else {
                out.provider = rest;
            }
            return out;
        }
        out.provider = rest.substr(0, next);
        out.agent    = rest.substr(next + 1);
        if (!out.agent.empty()) {
            out.agent_explicit = true;
        }
        return out;
    }

    bool is_agent_prompt_name(std::string_view name) noexcept {
        auto const dot = name.find('.');
        if (dot == std::string_view::npos || dot + 1 >= name.size()) {
            return false;
        }
        auto const mode = name.substr(0, dot);
        return mode == "ai" || mode == "chat";
    }

    void register_agent_prompts() {
        if (registered) {
            return;
        }
        registered = true;

        validate_agent_names();
        auto const agents = agent_nodes();

        // Build each name and summary in a reused buffer and move it into the
        // intern store, so the cross-product does not allocate a temporary per
        // concatenation.
        std::string name;
        std::string summary;
        for (auto const& provider : ai::all_providers()) {
            auto const&            info  = provider->info();
            auto const             token = strip_api(info.name);
            std::string_view const mode  = info.api ? "ai" : "chat";
            // The bare `<mode>.<token>` names stay with the static sink
            // registrations (they carry the provider help and completion); the
            // generated names add the agent suffix.
            for (auto const& value : agents) {
                name.clear();
                name.reserve(mode.size() + token.size() + value.name.size() + 2);
                name.append(mode);
                name.push_back('.');
                name.append(token);
                name.push_back('.');
                name.append(value.name);

                summary.clear();
                summary.reserve(value.description.size() + info.label.size() + 6);
                summary.append(value.description);
                summary.append(" via ");
                summary.append(info.label);
                summary.push_back('.');

                add(std::move(name), std::move(summary), value.fn);
            }
        }
        for (auto const& value : agents) {
            name.clear();
            name.reserve(value.name.size() + 3);
            name.append("ai.").append(value.name);
            summary.clear();
            summary.append(value.description).append(" (API provider).");
            add(std::move(name), std::move(summary), value.fn);

            name.clear();
            name.reserve(value.name.size() + 5);
            name.append("chat.").append(value.name);
            summary.clear();
            summary.append(value.description).append(" (web provider).");
            add(std::move(name), std::move(summary), value.fn);
        }
    }

} // namespace dana::agents
