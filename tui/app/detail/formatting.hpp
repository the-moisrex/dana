#ifndef DANA_TUI_APP_DETAIL_FORMATTING_HPP
#define DANA_TUI_APP_DETAIL_FORMATTING_HPP

// Small presentation and parsing helpers shared across the app translation
// units. They have no access to app state.

#include "../../acp/client.hpp"
#include "../../text.hpp"
#include "../../types.hpp"

#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

namespace dana::tui::detail {

    [[nodiscard]] std::string      command_slug(std::string_view label);
    [[nodiscard]] std::string      capitalize_first(std::string_view text);
    [[nodiscard]] acp::token_usage usage_from_json(nlohmann::json const& data);
    [[nodiscard]] std::string      format_usage(acp::token_usage const& usage);
    [[nodiscard]] std::string      response_footer(
      std::string_view        agent,
      std::string_view        model,
      std::int64_t            duration_ms,
      acp::token_usage const& usage,
      int                     exit_code = -1);
    [[nodiscard]] styled_line styled_response_footer(
      std::string_view        agent,
      std::string_view        model,
      std::int64_t            duration_ms,
      acp::token_usage const& usage,
      int                     exit_code,
      style const&            agent_style,
      style const&            rest_style);
    [[nodiscard]] std::string relative_time(double epoch);
    [[nodiscard]] std::string history_label(std::string const& text);
    [[nodiscard]] std::string clip_to_width(std::string const& text, int columns);
    [[nodiscard]] styled_line clip_styled_line(styled_line const& line, int columns);
    [[nodiscard]] std::string shell_quote(std::string_view value);
    // Plain-text rendering for the UI-only component kinds (notification,
    // question). Data components return an empty string because their text
    // already arrives through the normal output path.
    [[nodiscard]] std::string      component_text(std::string_view kind, nlohmann::json const& data);
    [[nodiscard]] std::string_view strip_redaction_legend(std::string_view text);
    [[nodiscard]] styled_line      make_line(std::string_view text, style const& text_style);
    [[nodiscard]] std::string      repeat(char32_t codepoint, int count);
    [[nodiscard]] std::string      base64_encode(std::string_view data);
    [[nodiscard]] std::string      slice_columns(std::string_view text, int start_column, int end_column);
    [[nodiscard]] std::string      pad_to_width(std::string const& text, int columns);

} // namespace dana::tui::detail

#endif // DANA_TUI_APP_DETAIL_FORMATTING_HPP
