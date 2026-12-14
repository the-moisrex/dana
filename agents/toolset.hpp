#pragma once

// The tools an agent advertises. A value, not a virtual hook: an agent builds
// the set it wants (plan omits edit/write/run) and hands it to the catalog and
// the tool runner. Catalog omission is token economy, never authorization.

#include <algorithm>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dana {
    struct prompt_descriptor;
} // namespace dana

namespace dana::agents {

    // A stable handle to a registered tool. Names remain the model-facing
    // identity; refs are for comparisons and metadata lookups.
    struct [[nodiscard]] tool_ref {
        tool_ref() = default;

        explicit tool_ref(prompt_descriptor const* descriptor) noexcept : descriptor_(descriptor) {}

        [[nodiscard]] explicit operator bool() const noexcept {
            return descriptor_ != nullptr;
        }

        [[nodiscard]] std::string_view name() const noexcept;

        // True when the tool can mutate the workspace.
        [[nodiscard]] bool edits_files() const noexcept;

        friend bool operator==(tool_ref const&, tool_ref const&) = default;

      private:
        prompt_descriptor const* descriptor_ = nullptr;
    };

    // Resolve a registered tool by name. Returns an empty ref for an unknown
    // name (the catalog treats those as absent).
    [[nodiscard]] tool_ref find_tool(std::string_view name);

    class [[nodiscard]] toolset {
      public:
        // `only` is a whitelist: once set (even empty), a tool outside it is not
        // visible. An unset whitelist means "every registered tool".
        void include(tool_ref tool);
        void exclude(tool_ref tool);
        void set_only(std::vector<tool_ref> tools);
        void clear_exclude();

        [[nodiscard]] bool visible(tool_ref tool) const noexcept;
        [[nodiscard]] bool can_edit() const;

        [[nodiscard]] bool only_active() const noexcept {
            return only_active_;
        }

        [[nodiscard]] std::span<tool_ref const> only() const noexcept {
            return only_;
        }

        [[nodiscard]] std::span<tool_ref const> exclude() const noexcept {
            return exclude_;
        }

      private:
        std::vector<tool_ref> only_;
        std::vector<tool_ref> exclude_;
        bool                  only_active_ = false;
    };

} // namespace dana::agents
