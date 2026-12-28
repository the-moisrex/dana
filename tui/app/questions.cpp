#include "app.hpp"

namespace dana::tui {

    void app::on_question(acp::question_request const& request) {
        dismiss_completions();
        question_        = request;
        has_question_    = true;
        overlay_         = overlay::question;
        question_index_  = 0;
        question_cursor_ = 0;
        question_typing_ = false;
        question_input_.clear();
        question_selected_.assign(request.items.size(), {});
        question_custom_.assign(request.items.size(), {});
    }

    void app::answer_question_option(int option_index) {
        if (!has_question_ || question_index_ < 0 || std::cmp_greater_equal(question_index_, question_.items.size())) {
            return;
        }
        auto const& item   = question_.items.at(static_cast<std::size_t>(question_index_));
        auto&       chosen = question_selected_.at(static_cast<std::size_t>(question_index_));
        auto const  count  = static_cast<int>(item.options.size());

        if (option_index >= 0 && option_index < count) {
            std::string const label = item.options.at(static_cast<std::size_t>(option_index)).label;
            if (item.multiple) {
                auto const found = std::ranges::find(chosen, label);
                if (found == chosen.end()) {
                    chosen.push_back(label);
                } else {
                    chosen.erase(found);
                }
                return;
            }
            chosen.assign(1, label);
            advance_question();
            return;
        }
        if (item.multiple && option_index == count) {
            advance_question();
            return;
        }
        // The custom row: switch to free-form input.
        question_typing_ = true;
        question_input_.clear();
    }

    void app::advance_question() {
        question_typing_ = false;
        question_input_.clear();
        ++question_index_;
        question_cursor_ = 0;
        if (std::cmp_greater_equal(question_index_, question_.items.size())) {
            submit_question();
        }
    }

    void app::submit_question() {
        if (!has_question_) {
            return;
        }
        nlohmann::json answers = nlohmann::json::array();
        for (std::size_t index = 0; index < question_.items.size(); ++index) {
            answers.push_back({
              {"selected", question_selected_.at(index)},
              {  "custom",   question_custom_.at(index)},
            });
        }
        client_->respond_question(question_.id, answers);
        has_question_ = false;
        overlay_      = overlay::none;
    }

} // namespace dana::tui
