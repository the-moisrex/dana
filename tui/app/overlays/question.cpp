#include "../../types.hpp"
#include "../../ui/element.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"

#include <algorithm>

namespace dana::tui {

    namespace {

        constexpr int kQuestionContentWidth = 56;

        constexpr int kQuestionPanelWidth = 64;

        constexpr int kQuestionPanelHeight = 20;

    } // namespace

    void app::build_question(screen& target, int width, int height) {
        if (!has_question_ || question_index_ < 0 || std::cmp_greater_equal(question_index_, question_.items.size())) {
            return;
        }
        auto const& item   = question_.items.at(static_cast<std::size_t>(question_index_));
        auto const& chosen = question_selected_.at(static_cast<std::size_t>(question_index_));

        std::vector<styled_line> header;
        header.push_back(
          detail::make_line(item.header.empty() ? "Question" : item.header,
                            theme_.base().with_fg(theme_.tool).with_attrs(attr_bold).with_bg(theme_.panel)));
        header.push_back(detail::make_line(item.question, theme_.base().with_bg(theme_.panel)));

        std::vector<std::pair<std::string, std::string>> rows;
        for (auto const& option : item.options) {
            std::string label = option.label;
            if (item.multiple) {
                bool const enabled = std::ranges::find(chosen, option.label) != chosen.end();
                label.insert(0, enabled ? "[x] " : "[ ] ");
            }
            rows.emplace_back(std::move(label), option.description);
        }
        if (item.multiple) {
            rows.emplace_back("Done", "confirm the selection");
        }
        rows.emplace_back("Type your own answer", "free-form text");

        std::vector<styled_line> body = detail::list_lines(
          rows,
          question_cursor_,
          theme_.panel_style(),
          theme_.base().with_bg(theme_.selection),
          kQuestionContentWidth);
        if (question_typing_) {
            body.push_back(
              detail::make_line("answer: " + question_input_.text() + "_", theme_.base().with_bg(theme_.panel)));
        }
        body.push_back(detail::make_line("Enter select · Esc cancel", theme_.dim().with_bg(theme_.panel)));

        element content = box(direction::vertical, {text(header, 0, 0), text(body, 0, 1)}, 0, 1);
        content.pad_x   = 1;
        content.pad_y   = 1;

        element panel = box(direction::vertical, {std::move(content)}, 0, 1);
        panel.border  = true;
        panel.title   = "Question";
        panel.st      = theme_.panel_style();
        layout(panel, detail::centered(width, height, kQuestionPanelWidth, kQuestionPanelHeight));
        paint(panel, target);
    }

    bool app::handle_question_key(key_event const& event) {
        if (!has_question_ || question_index_ < 0 || std::cmp_greater_equal(question_index_, question_.items.size())) {
            return true;
        }
        auto const& item = question_.items.at(static_cast<std::size_t>(question_index_));
        int const   rows = static_cast<int>(item.options.size()) + (item.multiple ? 1 : 0) + 1;

        if (question_typing_) {
            if (event.kind == key_kind::enter) {
                question_custom_.at(static_cast<std::size_t>(question_index_)) = question_input_.text();
                question_typing_                                               = false;
                question_input_.clear();
                advance_question();
                return true;
            }
            if (event.kind == key_kind::backspace) {
                if ((event.mods & (mod_alt | mod_ctrl)) != 0) {
                    (void) question_input_.backspace_word();
                } else {
                    (void) question_input_.backspace();
                }
                return true;
            }
            if (event.kind == key_kind::left) {
                question_input_.move_left();
                return true;
            }
            if (event.kind == key_kind::right) {
                question_input_.move_right();
                return true;
            }
            if (event.kind == key_kind::home) {
                question_input_.home();
                return true;
            }
            if (event.kind == key_kind::end) {
                question_input_.end();
                return true;
            }
            if (event.kind == key_kind::character && event.mods == 0) {
                question_input_.insert(encode_utf8(event.ch));
                return true;
            }
            return true;
        }

        if (event.kind == key_kind::up) {
            question_cursor_ = std::max(0, question_cursor_ - 1);
            return true;
        }
        if (event.kind == key_kind::down) {
            question_cursor_ = std::min(rows - 1, question_cursor_ + 1);
            return true;
        }
        if (event.kind == key_kind::enter) {
            answer_question_option(question_cursor_);
            return true;
        }
        return true;
    }

} // namespace dana::tui
