#pragma once

// Persistent per-directory command history with frecency ranking. History is
// keyed by exact command text; `uses` and `last_used` (epoch milliseconds)
// drive the score so frequently and recently used commands rank first.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dana::tui {

    struct [[nodiscard]] history_entry {
        std::string   text;
        std::uint64_t uses      = 0;
        std::int64_t  last_used = 0; // epoch milliseconds
    };

    // Seven-day half-life: a single use today outranks a handful of uses from
    // a month ago, while a heavily used command still stays near the top.
    constexpr double kHistoryHalfLifeMs = 7.0 * 86'400.0 * 1000.0;

    [[nodiscard]] double history_score(history_entry const& entry, std::int64_t now_ms);

    // Highest score first; ties break by last_used, uses, then text.
    [[nodiscard]] std::vector<history_entry>
    rank_history(std::vector<history_entry> entries, std::int64_t now_ms);

    // Add one use of `text`, updating its count and last-used timestamp.
    void record_history_use(std::vector<history_entry>& entries, std::string_view text, std::int64_t now_ms);

    // Merge a stored occurrence (e.g. a session message) without losing the
    // aggregated count or the newest timestamp.
    void seed_history_use(std::vector<history_entry>& entries, std::string_view text, std::int64_t when_ms);

    // Keep at most `max_entries` highest-ranked entries.
    void prune_history(std::vector<history_entry>& entries, std::size_t max_entries, std::int64_t now_ms);

    // Fuzzy search: match quality first, then frecency. Returns indices into
    // `entries`; an empty query ranks purely by frecency.
    [[nodiscard]] std::vector<std::size_t>
    search_history(std::vector<history_entry> const& entries, std::string_view query, std::int64_t now_ms);

    [[nodiscard]] std::string serialize_history(std::vector<history_entry> const& entries);
    // nullopt when the payload is not a valid history array.
    [[nodiscard]] std::optional<std::vector<history_entry>> deserialize_history(std::string_view raw);

    // Stable per-directory key in the unified state store's kv table.
    [[nodiscard]] std::string history_storage_key(std::string_view directory);

} // namespace dana::tui
