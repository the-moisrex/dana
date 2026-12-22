#pragma once

// Runtime registry queries over the descriptors registered by DANA_TOOL.
// Tools that only declare a descriptor should include tool_descriptor.hpp.

#include "tool_descriptor.hpp"

#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

namespace dana {
    std::span<tool_descriptor const> all_tools();

    // Dynamic tools discovered at runtime (MCP tools). They live beside the
    // fixed registry, are found by `find_tool`, and are advertised by `.tools`.
    // `register_dynamic_tool` copies the descriptor's borrowed strings into
    // stable storage and returns the stored copy.
    tool_descriptor const* register_dynamic_tool(tool_descriptor desc);
    void                   clear_dynamic_tools();
    // todo: can we make this `std::span`?
    [[nodiscard]] std::vector<tool_descriptor const*> dynamic_tools();

    /// Find tool based on name
    [[nodiscard]] tool_descriptor const* find_tool(std::string_view name) noexcept;

    // Locale-aware name ordering (LC_COLLATE from the environment), shared by
    // list/list.tools/delegate so the catalog has one order.
    bool tool_descriptor_less(tool_descriptor const* a, tool_descriptor const* b) noexcept;

    std::vector<std::string_view> list_tool_names();

    // The fixed registry capacity. A build that registers more tools than this
    // fails loudly (see register_tool) instead of silently dropping one.
    inline constexpr std::size_t tool_registry_capacity = 512;

} // namespace dana
