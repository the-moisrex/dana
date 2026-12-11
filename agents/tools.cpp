#include "agent.hpp"

#include <algorithm>

namespace dana::agents {

    std::vector<prompt_descriptor const*> agent_context::tools() const {
        std::vector<prompt_descriptor const*> out;
        for (auto const& descriptor : get_all_prompts()) {
            if (visible(descriptor.name)) {
                out.push_back(&descriptor);
            }
        }
        for (auto const* descriptor : get_dynamic_prompts()) {
            if (descriptor != nullptr && visible(descriptor->name)) {
                out.push_back(descriptor);
            }
        }
        return out;
    }

    bool agent_context::visible(std::string_view name) const {
        return owner_ == nullptr || owner_->visible(name);
    }

    std::vector<std::string> visible_tool_names(agent const& value) {
        std::vector<std::string> out;
        for (auto const& descriptor : get_all_prompts()) {
            if (value.visible(descriptor.name)) {
                out.emplace_back(descriptor.name);
            }
        }
        for (auto const* descriptor : get_dynamic_prompts()) {
            if (descriptor != nullptr && value.visible(descriptor->name)) {
                out.emplace_back(descriptor->name);
            }
        }
        return out;
    }

} // namespace dana::agents
