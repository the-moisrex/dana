#ifndef DANA_TUI_APP_DETAIL_CHAIN_HPP
#define DANA_TUI_APP_DETAIL_CHAIN_HPP

// Chain-script parsing helpers shared by completion, submission, script
// rendering and session restoration.

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dana::tui::detail {

    struct chain_token {
        std::string text;
        bool        quoted = false;
    };

    [[nodiscard]] std::vector<std::string>   chain_tokens(std::string_view text);
    [[nodiscard]] std::vector<chain_token>   chain_tokens_quoted(std::string_view text);
    [[nodiscard]] std::vector<std::string>   split_script_lines(std::string_view script);
    [[nodiscard]] std::string                bang_to_cli(std::string_view text);
    [[nodiscard]] std::optional<std::string> note_content(std::string_view text);

} // namespace dana::tui::detail

#endif // DANA_TUI_APP_DETAIL_CHAIN_HPP
