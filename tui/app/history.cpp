#include "../ui/history.hpp"

#include "../../core/state.hpp"
#include "../ui/fuzzy.hpp"
#include "app.hpp"
#include "detail/formatting.hpp"

namespace dana::tui {

    namespace {

        std::int64_t history_now_ms() {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::system_clock::now().time_since_epoch())
              .count();
        }

        constexpr int kHistoryLimit = 500;

        constexpr int kHistorySessionLimit = 100;

    } // namespace

    void app::record_history(std::string const& text) {
        if (text.empty()) {
            return;
        }
        // Monotonic within a millisecond so two submissions in the same tick
        // still keep a deterministic newest-first order.
        std::int64_t now = history_now_ms();
        for (auto const& item : history_entries_) {
            now = std::max(now, item.last_used + 1);
        }
        record_history_use(history_entries_, text, now);
        prune_history(history_entries_, static_cast<std::size_t>(kHistoryLimit), now);
        persist_history();
        sync_composer_history();
    }

    void app::load_history() {
        history_entries_.clear();
        if (options_.cwd.empty()) {
            sync_composer_history();
            return;
        }

        std::string error;
        auto const  raw = state::kv_get(history_storage_key(options_.cwd), error);
        if (raw) {
            if (auto parsed = deserialize_history(*raw)) {
                history_entries_ = std::move(*parsed);
                auto const now   = history_now_ms();
                prune_history(history_entries_, static_cast<std::size_t>(kHistoryLimit), now);
                sync_composer_history();
                return;
            }
        }

        // First run for this directory (or a corrupt payload): seed usage from
        // the stored user messages, which carry their own timestamps.
        state::session_filter filter;
        filter.directory = options_.cwd;
        filter.kind      = "tui";
        filter.limit     = static_cast<std::size_t>(kHistorySessionLimit);
        auto sessions    = state::list_sessions(filter, error);

        for (auto const& session : std::views::reverse(sessions)) {
            for (auto const& message : state::session_messages(session.id, error)) {
                if (message.role != "user") {
                    continue;
                }
                auto const        data = nlohmann::json::parse(message.data, nullptr, false);
                std::string const text = data.is_object() ? data.value("text", std::string{}) : std::string{};
                if (!text.empty()) {
                    seed_history_use(history_entries_, text, message.time_created * 1000);
                }
            }
        }
        auto const now = history_now_ms();
        prune_history(history_entries_, static_cast<std::size_t>(kHistoryLimit), now);
        persist_history();
        sync_composer_history();
    }

    void app::persist_history() {
        if (options_.cwd.empty()) {
            return;
        }
        std::string error;
        (void) state::kv_set(history_storage_key(options_.cwd), serialize_history(history_entries_), error);
    }

    void app::sync_composer_history() {
        // Up/Down recall commands in recency order (newest first from back()),
        // independent of the frecency ranking used by the Ctrl+R overlay.
        std::vector<history_entry const*> ordered;
        ordered.reserve(history_entries_.size());
        for (auto const& item : history_entries_) {
            ordered.push_back(&item);
        }
        std::ranges::sort(ordered, [](history_entry const* lhs, history_entry const* rhs) {
            if (lhs->last_used != rhs->last_used) {
                return lhs->last_used < rhs->last_used;
            }
            if (lhs->uses != rhs->uses) {
                return lhs->uses < rhs->uses;
            }
            return lhs->text < rhs->text;
        });
        std::vector<std::string> texts;
        texts.reserve(ordered.size());
        for (auto const* item : ordered) {
            texts.push_back(item->text);
        }
        composer_.history_set(std::move(texts));
    }

    void app::open_history_search() {
        dismiss_completions();
        overlay_ = overlay::history;
        history_query_.clear();
        list_.index  = 0;
        list_.scroll = 0;
        refresh_history_matches();
    }

    void app::refresh_history_matches() {
        history_matches_ = search_history(history_entries_, history_query_, history_now_ms());
        list_.index      = std::clamp(list_.index, 0, std::max(0, static_cast<int>(history_matches_.size()) - 1));
    }

    void app::apply_history_match() {
        if (history_matches_.empty()) {
            overlay_ = overlay::none;
            return;
        }
        std::size_t const entry_index = history_matches_.at(static_cast<std::size_t>(list_.index));
        std::string const text        = history_entries_.at(entry_index).text;
        auto const&       entries     = composer_.history();
        auto const        found       = std::ranges::find(entries, text);
        if (found != entries.end()) {
            composer_.history_jump(static_cast<std::size_t>(std::distance(entries.begin(), found)));
        } else {
            composer_.set_text(text);
        }
        dismiss_completions();
        overlay_ = overlay::none;
    }

} // namespace dana::tui
