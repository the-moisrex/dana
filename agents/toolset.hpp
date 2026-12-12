#pragma once

// The tools an agent advertises. A value, not a virtual hook: an agent builds
// the set it wants (plan omits edit/write/run) and hands it to the catalog and
// the tool runner. Catalog omission is token economy, never authorization.

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace dana::agents {

    struct [[nodiscard]] toolset {
        // Empty `only` means "every registered tool".
        std::vector<std::string> only;
        std::vector<std::string> exclude;

        [[nodiscard]] bool visible(std::string_view name) const {
            if (!only.empty() && std::ranges::find(only, name) == only.end()) {
                return false;
            }
            return std::ranges::find(exclude, name) == exclude.end();
        }

        [[nodiscard]] bool can_edit() const {
            return visible("edit") || visible("write");
        }

        void exclude_tool(std::string_view name) {
            if (std::ranges::find(exclude, name) == exclude.end()) {
                exclude.emplace_back(name);
            }
        }
    };

} // namespace dana::agents
