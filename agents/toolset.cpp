#include "toolset.hpp"

#include "../runtime/prompt_registry.hpp"

#include <algorithm>
#include <ranges>
#include <utility>

namespace dana::agents {

    std::string_view tool_ref::name() const noexcept {
        return descriptor_ == nullptr ? std::string_view{} : descriptor_->name;
    }

    bool tool_ref::edits_files() const noexcept {
        return descriptor_ != nullptr && descriptor_->edits_files;
    }

    tool_ref find_tool(std::string_view name) {
        return tool_ref{find_prompt(name)};
    }

    void toolset::include(tool_ref tool) {
        if (!tool) {
            return;
        }
        only_active_ = true;
        if (std::ranges::find(only_, tool) == only_.end()) {
            only_.push_back(tool);
        }
    }

    void toolset::exclude(tool_ref tool) {
        if (!tool) {
            return;
        }
        if (std::ranges::find(exclude_, tool) == exclude_.end()) {
            exclude_.push_back(tool);
        }
    }

    void toolset::set_only(std::vector<tool_ref> tools) {
        only_        = std::move(tools);
        only_active_ = true;
    }

    void toolset::clear_exclude() {
        exclude_.clear();
    }

    bool toolset::visible(tool_ref tool) const noexcept {
        if (!tool) {
            return false;
        }
        if (only_active_ && std::ranges::find(only_, tool) == only_.end()) {
            return false;
        }
        return std::ranges::find(exclude_, tool) == exclude_.end();
    }

    bool toolset::can_edit() const {
        auto const editable = [this](tool_ref tool) {
            return tool.edits_files() && visible(tool);
        };
        auto const as_ref = [](prompt_descriptor const& descriptor) {
            return tool_ref{&descriptor};
        };

        if (only_active_) {
            return std::ranges::any_of(only_, editable);
        }
        if (std::ranges::any_of(get_all_prompts(), editable, as_ref)) {
            return true;
        }
        auto const dynamic = get_dynamic_prompts();
        return std::ranges::any_of(dynamic, editable, [](prompt_descriptor const* descriptor) {
            return tool_ref{descriptor};
        });
    }

} // namespace dana::agents
