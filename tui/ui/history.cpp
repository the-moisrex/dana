#include "history.hpp"

#include "fuzzy.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>

namespace dana::tui {

    namespace {

        using json = nlohmann::json;

        bool entry_better(history_entry const& lhs, history_entry const& rhs, std::int64_t now_ms) {
            double const lhs_score = history_score(lhs, now_ms);
            double const rhs_score = history_score(rhs, now_ms);
            if (lhs_score != rhs_score) {
                return lhs_score > rhs_score;
            }
            if (lhs.last_used != rhs.last_used) {
                return lhs.last_used > rhs.last_used;
            }
            if (lhs.uses != rhs.uses) {
                return lhs.uses > rhs.uses;
            }
            return lhs.text < rhs.text;
        }

    } // namespace

    double history_score(history_entry const& entry, std::int64_t now_ms) {
        if (entry.uses == 0) {
            return 0.0;
        }
        double const age_ms = static_cast<double>(std::max<std::int64_t>(0, now_ms - entry.last_used));
        return static_cast<double>(entry.uses) * std::pow(0.5, age_ms / kHistoryHalfLifeMs);
    }

    std::vector<history_entry> rank_history(std::vector<history_entry> entries, std::int64_t now_ms) {
        std::ranges::sort(entries, [now_ms](history_entry const& lhs, history_entry const& rhs) {
            return entry_better(lhs, rhs, now_ms);
        });
        return entries;
    }

    void record_history_use(std::vector<history_entry>& entries, std::string_view text, std::int64_t now_ms) {
        if (text.empty()) {
            return;
        }
        for (auto& entry : entries) {
            if (entry.text == text) {
                ++entry.uses;
                entry.last_used = std::max(entry.last_used, now_ms);
                return;
            }
        }
        entries.push_back(history_entry{.text = std::string(text), .uses = 1, .last_used = now_ms});
    }

    void seed_history_use(std::vector<history_entry>& entries, std::string_view text, std::int64_t when_ms) {
        if (text.empty()) {
            return;
        }
        for (auto& entry : entries) {
            if (entry.text == text) {
                ++entry.uses;
                entry.last_used = std::max(entry.last_used, when_ms);
                return;
            }
        }
        entries.push_back(history_entry{.text = std::string(text), .uses = 1, .last_used = when_ms});
    }

    void prune_history(std::vector<history_entry>& entries, std::size_t max_entries, std::int64_t now_ms) {
        if (entries.size() <= max_entries) {
            return;
        }
        entries = rank_history(std::move(entries), now_ms);
        entries.resize(max_entries);
    }

    std::vector<std::size_t>
    search_history(std::vector<history_entry> const& entries, std::string_view query, std::int64_t now_ms) {
        struct candidate {
            int           fuzzy_score = 0;
            double        score       = 0.0;
            std::int64_t  last_used   = 0;
            std::uint64_t uses        = 0;
            std::size_t   index       = 0;
        };

        std::vector<candidate> scored;
        scored.reserve(entries.size());
        for (std::size_t index = 0; index < entries.size(); ++index) {
            auto const& entry  = entries.at(index);
            auto const  result = fuzzy_match(entry.text, query);
            if (!result.matched) {
                continue;
            }
            scored.push_back(candidate{
              .fuzzy_score = result.score,
              .score       = history_score(entry, now_ms),
              .last_used   = entry.last_used,
              .uses        = entry.uses,
              .index       = index,
            });
        }
        std::ranges::sort(scored, [&entries](candidate const& lhs, candidate const& rhs) {
            if (lhs.fuzzy_score != rhs.fuzzy_score) {
                return lhs.fuzzy_score > rhs.fuzzy_score;
            }
            if (lhs.score != rhs.score) {
                return lhs.score > rhs.score;
            }
            if (lhs.last_used != rhs.last_used) {
                return lhs.last_used > rhs.last_used;
            }
            if (lhs.uses != rhs.uses) {
                return lhs.uses > rhs.uses;
            }
            return entries.at(lhs.index).text < entries.at(rhs.index).text;
        });

        std::vector<std::size_t> out;
        out.reserve(scored.size());
        for (auto const& item : scored) {
            out.push_back(item.index);
        }
        return out;
    }

    std::string serialize_history(std::vector<history_entry> const& entries) {
        json array = json::array();
        for (auto const& entry : entries) {
            array.push_back(json{
              {     "text",      entry.text},
              {     "uses",      entry.uses},
              {"last_used", entry.last_used},
            });
        }
        return array.dump();
    }

    std::optional<std::vector<history_entry>> deserialize_history(std::string_view raw) {
        json data = json::parse(raw.begin(), raw.end(), nullptr, false);
        if (data.is_discarded() || !data.is_array()) {
            return std::nullopt;
        }
        std::vector<history_entry> entries;
        for (auto const& item : data) {
            if (!item.is_object()) {
                return std::nullopt;
            }
            auto const text = item.find("text");
            if (text == item.end() || !text->is_string() || text->get<std::string>().empty()) {
                return std::nullopt;
            }
            auto const uses      = item.find("uses");
            auto const last_used = item.find("last_used");
            if (uses == item.end() || !uses->is_number_integer() || last_used == item.end() ||
                !last_used->is_number_integer())
            {
                return std::nullopt;
            }
            std::uint64_t use_count = 0;
            if (uses->is_number_unsigned()) {
                use_count = uses->get<std::uint64_t>();
            } else {
                auto const signed_uses = uses->get<std::int64_t>();
                if (signed_uses < 0) {
                    return std::nullopt;
                }
                use_count = static_cast<std::uint64_t>(signed_uses);
            }
            std::int64_t timestamp = 0;
            if (last_used->is_number_unsigned()) {
                auto const unsigned_time = last_used->get<std::uint64_t>();
                if (unsigned_time > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
                    return std::nullopt;
                }
                timestamp = static_cast<std::int64_t>(unsigned_time);
            } else {
                timestamp = last_used->get<std::int64_t>();
            }
            entries.push_back(history_entry{
              .text      = text->get<std::string>(),
              .uses      = use_count,
              .last_used = timestamp,
            });
        }
        return entries;
    }

    std::string history_storage_key(std::string_view directory) {
        // FNV-1a, fixed here rather than `std::hash` so the key is stable
        // across runs and standard libraries.
        std::uint64_t hash = 14'695'981'039'346'656'037ULL;
        for (char const value : directory) {
            hash ^= static_cast<std::uint64_t>(static_cast<unsigned char>(value));
            hash *= 1'099'511'628'211ULL;
        }
        char buffer[17];
        std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(hash));
        return std::string("tui.history.v1.") + buffer;
    }

} // namespace dana::tui
