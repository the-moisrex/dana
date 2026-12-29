#include "../../core/state.hpp"
#include "../../core/strings.hpp"
#include "../text.hpp"
#include "app.hpp"
#include "detail/agent.hpp"
#include "detail/formatting.hpp"

#include <array>
#include <cstdio>

namespace dana::tui {

    namespace {

        constexpr std::size_t kModelBufferSize = 1024;

    } // namespace

    void app::refresh_agents() {
        auto const& advertised = client_->agents();
        if (!advertised.empty()) {
            agents_ = advertised;
        }
        update_agent_index();
        assign_agent_colors();
    }

    void app::assign_agent_colors() {
        agent_colors_.clear();
        std::vector<color> used = detail::builtin_agent_colors();
        used.reserve(used.size() + agents_.size());

        // Hand-picked colors first, so a custom agent cannot claim one before
        // the built-in it belongs to is seen.
        for (auto const& agent : agents_) {
            if (auto const color = detail::builtin_agent_color(agent.name); color.has_value()) {
                agent_colors_.emplace(agent.name, *color);
            }
        }
        for (auto const& agent : agents_) {
            if (agent_colors_.contains(agent.name)) {
                continue;
            }
            color const assigned = detail::unique_agent_color(agent.name, used);
            used.push_back(assigned);
            agent_colors_.emplace(agent.name, assigned);
        }
    }

    void app::update_agent_index() {
        for (std::size_t index = 0; index < agents_.size(); ++index) {
            if (agents_.at(index).name == agent_) {
                agent_index_ = static_cast<int>(index);
                return;
            }
        }
        agent_index_ = 0;
        if (!agents_.empty()) {
            agent_ = agents_.front().name;
        }
    }

    acp::agent_entry const* app::current_agent() const {
        if (agents_.empty()) {
            return nullptr;
        }
        int const index = std::clamp(agent_index_, 0, static_cast<int>(agents_.size()) - 1);
        return &agents_.at(static_cast<std::size_t>(index));
    }

    color app::agent_color() const {
        std::string_view const name =
          current_agent() != nullptr ? std::string_view(current_agent()->name) : std::string_view(agent_);
        if (auto const found = agent_colors_.find(std::string(name)); found != agent_colors_.end()) {
            return found->second;
        }
        return detail::agent_color_for(name);
    }

    color app::agent_color_for_name(std::string_view const name) const {
        if (name.empty()) {
            return agent_color();
        }
        if (auto const found = agent_colors_.find(std::string(name)); found != agent_colors_.end()) {
            return found->second;
        }
        return detail::agent_color_for(name);
    }

    std::string app::agent_label() const {
        if (auto const* selected = current_agent(); selected != nullptr) {
            return detail::capitalize_first(selected->title.empty() ? selected->name : selected->title);
        }
        return detail::capitalize_first(agent_);
    }

    void app::select_agent(std::string const& name) {
        if (name.empty()) {
            return;
        }
        agent_ = name;
        update_agent_index();
        if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
            tabs_.at(static_cast<std::size_t>(active_tab_)).agent = agent_;
        }
        // Only a session the engine currently holds can be changed; a tab that
        // still needs a resume will pass the agent on `session/resume`.
        if (!session_id_.empty() && !needs_resume_ && client_->alive()) {
            std::string error;
            if (!client_->set_agent(session_id_, agent_, error)) {
                add_entry(entry_kind::error, error);
                return;
            }
        }
        // The badge in the status bar already names the agent; a transient
        // "agent: …" message would only duplicate it.
        status_.clear();
    }

    void app::apply_agent_from_engine(std::string const& name) {
        if (name.empty()) {
            return;
        }
        agent_ = name;
        for (std::size_t index = 0; index < agents_.size(); ++index) {
            if (agents_.at(index).name == name) {
                agent_index_ = static_cast<int>(index);
                break;
            }
        }
        if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
            tabs_.at(static_cast<std::size_t>(active_tab_)).agent = agent_;
        }
        status_.clear();
    }

    void app::cycle_agent() {
        if (agents_.empty()) {
            return;
        }
        int const next =
          (std::clamp(agent_index_, 0, static_cast<int>(agents_.size()) - 1) + 1) % static_cast<int>(agents_.size());
        select_agent(agents_.at(static_cast<std::size_t>(next)).name);
    }

    void app::refresh_models() {
        models_.clear();
        if (provider_.empty()) {
            return;
        }
        std::string const binary = acp::find_prompt_binary();
        std::string const cmd    = detail::shell_quote(binary) + " ai." + provider_ + " --list 2>/dev/null";
        // NOLINTNEXTLINE(bugprone-command-processor, cert-env33-c)
        FILE* pipe               = ::popen(cmd.c_str(), "r");
        if (pipe == nullptr) {
            return;
        }
        std::array<char, kModelBufferSize> line{};
        while (std::fgets(line.data(), static_cast<int>(line.size()), pipe) != nullptr) {
            auto const value = dana::text::trim_view(line.data());
            if (value.empty()) {
                continue;
            }
            auto const space = value.find_first_of(" \t");
            models_.emplace_back(value.substr(0, space));
        }
        (void) ::pclose(pipe);
    }

} // namespace dana::tui
