#include "app.hpp"

#include <algorithm>

namespace dana::tui {

    void app::add_entry(
      entry_kind  kind,
      std::string text,
      std::string title,
      std::string status,
      std::string identifier,
      bool        plain,
      bool        folded) {
        entry value;
        value.kind   = kind;
        value.text   = std::move(text);
        value.title  = std::move(title);
        value.status = std::move(status);
        value.id     = std::move(identifier);
        value.plain  = plain;
        value.folded = folded;
        transcript_.push_back(std::move(value));
    }

    app::entry* app::find_entry(std::string_view identifier) {
        for (auto& iter : std::views::reverse(transcript_)) {
            if (iter.id == identifier) {
                return &iter;
            }
        }
        return nullptr;
    }

    void app::clear_transcript() {
        transcript_.clear();
        message_index_.clear();
        thought_index_.clear();
        script_.clear();
        scroll_       = 0;
        current_turn_ = 0;
    }

    void app::toggle_entry(std::size_t index) {
        if (index >= transcript_.size()) {
            return;
        }
        transcript_.at(index).expanded = !transcript_.at(index).expanded;
        redraw_                        = true;
    }

    void app::toggle_all_folds() {
        if (preview_active_) {
            return;
        }
        std::vector<std::size_t> targets;
        for (auto const& hit : last_line_hits_) {
            if (!hit.fold_header || hit.entry < 0) {
                continue;
            }
            auto const index = static_cast<std::size_t>(hit.entry);
            if (std::ranges::find(targets, index) == targets.end()) {
                targets.push_back(index);
            }
        }
        if (targets.empty()) {
            return;
        }
        bool const any_collapsed = std::ranges::any_of(targets, [this](std::size_t index) {
            return index < transcript_.size() && !transcript_.at(index).expanded;
        });
        for (std::size_t const index : targets) {
            if (index < transcript_.size()) {
                transcript_.at(index).expanded = any_collapsed;
            }
        }
        redraw_ = true;
    }

    int app::fold_target_at(int screen_y) const {
        if (preview_active_ || screen_y < last_body_top_ || screen_y >= last_body_top_ + last_body_height_) {
            return -1;
        }
        int const index = last_transcript_start_ + (screen_y - last_body_top_);
        if (index < 0 || std::cmp_greater_equal(index, last_line_hits_.size())) {
            return -1;
        }
        auto const& hit = last_line_hits_.at(static_cast<std::size_t>(index));
        return hit.fold_header ? hit.entry : -1;
    }

    int app::entry_target_at(int screen_y) const {
        if (preview_active_ || screen_y < last_body_top_ || screen_y >= last_body_top_ + last_body_height_) {
            return -1;
        }
        int const index = last_transcript_start_ + (screen_y - last_body_top_);
        if (index < 0 || std::cmp_greater_equal(index, last_line_hits_.size())) {
            return -1;
        }
        return last_line_hits_.at(static_cast<std::size_t>(index)).entry;
    }

    int app::next_turn_index() const {
        int next = 0;
        for (auto const& item : transcript_) {
            if (item.turn >= 0) {
                next = std::max(next, item.turn + 1);
            }
        }
        return next;
    }

} // namespace dana::tui
