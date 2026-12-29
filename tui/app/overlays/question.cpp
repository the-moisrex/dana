#include "../../types.hpp"
#include "../app.hpp"
#include "../detail/formatting.hpp"
#include "helpers.hpp"
#include "list.hpp"

#include <algorithm>
#include <cstddef>
#include <string>

namespace dana::tui {

    namespace {

        constexpr int kQuestionPanelWidth = 72;

    } // namespace

    void app::build_question(screen& target, int width, int height) {
        if (!has_question_ || question_index_ < 0 || std::cmp_greater_equal(question_index_, question_.items.size())) {
            return;
        }
        auto const& item   = question_.items.at(static_cast<std::size_t>(question_index_));
        auto const& chosen = question_selected_.at(static_cast<std::size_t>(question_index_));

        overlay_header_.clear();
        overlay_header_.push_back(
          detail::make_line(item.header.empty() ? "Question" : item.header,
                            theme_.base().with_fg(theme_.tool).with_attrs(attr_bold).with_bg(theme_.panel)));
        overlay_header_.push_back(detail::make_line(item.question, theme_.base().with_bg(theme_.panel)));

        overlay_labels_.clear();
        overlay_hints_.clear();
        overlay_labels_.reserve(item.options.size() + 2);
        overlay_hints_.reserve(item.options.size() + 2);
        for (auto const& option : item.options) {
            std::string label = option.label;
            if (item.multiple) {
                bool const enabled = std::ranges::find(chosen, option.label) != chosen.end();
                label.insert(0, enabled ? "[x] " : "[ ] ");
            }
            overlay_labels_.push_back(std::move(label));
            overlay_hints_.push_back(option.description);
        }
        if (item.multiple) {
            overlay_labels_.emplace_back("Done");
            overlay_hints_.emplace_back("confirm the selection");
        }
        overlay_labels_.emplace_back("Type your own answer");
        overlay_hints_.emplace_back("free-form text");

        overlay_rows_.clear();
        overlay_rows_.reserve(overlay_labels_.size());
        for (std::size_t index = 0; index < overlay_labels_.size(); ++index) {
            overlay_rows_.emplace_back(overlay_labels_.at(index), overlay_hints_.at(index));
        }

        overlay_trailing_.clear();
        if (question_typing_) {
            overlay_trailing_.push_back(
              detail::make_line("answer: " + question_input_.text() + "_", theme_.base().with_bg(theme_.panel)));
        }

        detail::list_overlay options;
        options.title       = "Question";
        options.footer      = "Enter select · Esc cancel";
        options.rows        = overlay_rows_;
        options.header      = overlay_header_;
        options.trailing    = overlay_trailing_;
        options.lines       = &overlay_lines_;
        options.state       = &list_;
        options.panel_width = kQuestionPanelWidth;
        (void) detail::paint_list_overlay(target, width, height, options, theme_);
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
                if ((static_cast<unsigned>(event.mods) & static_cast<unsigned>(mod_alt | mod_ctrl)) != 0) {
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

        if (detail::list_navigate(event, rows, list_, detail::list_selection::single)) {
            return true;
        }
        if (event.kind == key_kind::enter) {
            answer_question_option(list_.index);
            return true;
        }
        return true;
    }

} // namespace dana::tui
