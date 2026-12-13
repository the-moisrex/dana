#pragma once

// The tools an agent advertises. A value, not a virtual hook: an agent builds
// the set it wants (plan omits edit/write/run) and hands it to the catalog and
// the tool runner. Catalog omission is token economy, never authorization.

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace dana::agents {

    // todo: writing toolset by name is an absolutely stupid idea; at least we can use function pointer or hash of the name or function pointer to the registry or a registry index.
    struct [[nodiscard]] toolset {
        // Empty `only` means "every registered tool".
        std::vector<std::string> only;
        std::vector<std::string> exclude;

        // todo: make these functions either free function, or make the member fields private.

        [[nodiscard]] bool visible(std::string_view name) const {
            if (!only.empty() && std::ranges::find(only, name) == only.end()) {
                return false;
            }
            return std::ranges::find(exclude, name) == exclude.end();
        }

        // todo: hand-writing this here is stupid, the tool themselves should describe if they're editable or not, and we should extract that information from them when they register themselves.
        [[nodiscard]] bool can_edit() const {
            return visible("edit") || visible("write");
        }

        // todo: this is stupid, we just could've used std::set or something, why use vector and do this?
        void exclude_tool(std::string_view name) {
            if (std::ranges::find(exclude, name) == exclude.end()) {
                exclude.emplace_back(name);
            }
        }
    };

} // namespace dana::agents
