#include "permission.hpp"

#include "../core/state.hpp"
#include "../runtime/stage.hpp"

#include <print>
#include <utility>

namespace dana::agents {

    permission::policy
    build_user_policy(view const& v, bool const read_only, std::span<permission::rule const> const agent_rules) {
        std::string                   error;
        auto const&                   env     = env_of(v);
        auto const                    project = env.working_dir.string();
        auto const                    saved   = state::permission_list(project, error);
        std::vector<permission::rule> grants;
        grants.reserve(saved.size());
        for (auto const& record : saved) {
            grants.push_back({record.action, record.resource, permission::effect::allow});
        }
        auto base = permission::default_agent_policy(read_only);

        std::string config_error;
        auto const  user_rules = permission::load_rules(permission::user_permissions_path(), config_error);
        if (!config_error.empty()) {
            std::println(stderr, "prompt: {}", config_error);
        }
        config_error.clear();
        auto const root          = env.git_root.empty() ? env.working_dir : env.git_root;
        auto const project_rules = permission::load_rules(root / ".prompt" / "permissions.json", config_error);
        if (!config_error.empty()) {
            std::println(stderr, "prompt: {}", config_error);
        }
        if (!user_rules.empty()) {
            base = permission::override_with(std::move(base), user_rules);
        }
        if (!project_rules.empty()) {
            base = permission::override_with(std::move(base), project_rules);
        }
        if (!agent_rules.empty()) {
            base = permission::override_with(std::move(base),
                                             std::vector<permission::rule>(agent_rules.begin(), agent_rules.end()));
        }
        return permission::with_saved_grants(std::move(base), grants);
    }

    resolved_permission
    compose_gate(permission_gate agent, transport_policy transport, view const& chain, bool const read_only) {
        resolved_permission resolved;
        resolved.policy = std::make_shared<permission::policy const>(build_user_policy(chain, read_only, agent.rules));
        resolved.gate   = std::move(agent);
        resolved.ask    = std::move(transport.ask);
        resolved.on_always    = std::move(transport.on_always);
        resolved.ask_question = std::move(transport.ask_question);
        return resolved;
    }

} // namespace dana::agents
