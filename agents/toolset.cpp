#include "toolset.hpp"

#include "../runtime/tool_registry.hpp"

#include <algorithm>
#include <ranges>
#include <utility>

namespace dana::agents {

    std::string_view tool_ref::name() const noexcept {
        return m_descriptor == nullptr ? std::string_view{} : m_descriptor->name;
    }

    bool tool_ref::edits_files() const noexcept {
        return m_descriptor != nullptr && m_descriptor->edits_files;
    }

    access tool_ref::required() const noexcept {
        return m_descriptor == nullptr ? access::all : m_descriptor->required;
    }

    tool_ref find_tool(std::string_view name) {
        return tool_ref{dana::find_tool(name)};
    }

    void toolset::include(tool_ref tool) {
        if (!tool) {
            return;
        }
        m_only_active = true;
        if (std::ranges::find(m_only, tool) == m_only.end()) {
            m_only.push_back(tool);
        }
    }

    void toolset::exclude(tool_ref tool) {
        if (!tool) {
            return;
        }
        if (std::ranges::find(m_exclude, tool) == m_exclude.end()) {
            m_exclude.push_back(tool);
        }
    }

    void toolset::set_only(std::vector<tool_ref> tools) {
        m_only        = std::move(tools);
        m_only_active = true;
    }

    void toolset::clear_exclude() {
        m_exclude.clear();
    }

    bool toolset::visible(tool_ref tool) const noexcept {
        if (!tool || !covers(m_access, tool.required())) {
            return false;
        }
        if (m_only_active && std::ranges::find(m_only, tool) == m_only.end()) {
            return false;
        }
        return std::ranges::find(m_exclude, tool) == m_exclude.end();
    }

    bool toolset::can_edit() const {
        auto const editable = [this](tool_ref tool) {
            return tool.edits_files() && visible(tool);
        };
        auto const as_ref = [](tool_descriptor const& descriptor) {
            return tool_ref{&descriptor};
        };

        if (m_only_active) {
            return std::ranges::any_of(m_only, editable);
        }
        if (std::ranges::any_of(all_tools(), editable, as_ref)) {
            return true;
        }
        auto const dynamic = dynamic_tools();
        return std::ranges::any_of(dynamic, editable, [](tool_descriptor const* descriptor) {
            return tool_ref{descriptor};
        });
    }

} // namespace dana::agents
