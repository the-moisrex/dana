#ifndef DANA_TUI_APP_DETAIL_AGENT_HPP
#define DANA_TUI_APP_DETAIL_AGENT_HPP

// Agent presentation helpers: badge colors, script token coloring and the
// argv used to spawn the ACP child.

#include "../../text.hpp"
#include "../../types.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dana::tui::detail {

    [[nodiscard]] std::vector<color>       builtin_agent_colors();
    [[nodiscard]] std::optional<color>     builtin_agent_color(std::string_view name) noexcept;
    [[nodiscard]] color                    agent_color_for(std::string_view name) noexcept;
    [[nodiscard]] color                    unique_agent_color(std::string_view name, std::vector<color> const& used);
    [[nodiscard]] color                    tool_color_for(std::string_view name);
    [[nodiscard]] styled_line              style_script_line(std::string_view text, style const& base);
    [[nodiscard]] std::vector<std::string> agent_argv(
      std::string const&              prompt_binary,
      std::string const&              provider,
      std::string const&              model,
      std::vector<std::string> const& extra,
      bool                            yes);

} // namespace dana::tui::detail

#endif // DANA_TUI_APP_DETAIL_AGENT_HPP
