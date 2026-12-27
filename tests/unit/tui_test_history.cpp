#include "../../tui/ui/history.hpp"

#include <cstdint>
#include <print>
#include <string>
#include <vector>

using namespace dana::tui;

namespace {

    int failures = 0;

    void check(bool condition, char const* what) {
        if (!condition) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    constexpr std::int64_t kNow = 1'700'000'000'000LL;
    constexpr std::int64_t kDay = 86'400'000LL;

    void test_record_and_seed_aggregate_usage() {
        std::vector<history_entry> entries;
        record_history_use(entries, "git status", kNow);
        record_history_use(entries, "git status", kNow + 5);
        seed_history_use(entries, "git status", kNow + 10);
        seed_history_use(entries, "git status", kNow - 100);
        check(entries.size() == 1, "repeated commands collapse into one entry");
        check(entries.front().uses == 4, "uses counts live and seeded occurrences");
        check(entries.front().last_used == kNow + 10, "last_used keeps the newest timestamp");
    }

    void test_score_weights_count_and_recency() {
        history_entry const old_popular{.text = "old", .uses = 5, .last_used = kNow - 30 * kDay};
        history_entry const recent_once{.text = "new", .uses = 1, .last_used = kNow};
        check(history_score(recent_once, kNow) > history_score(old_popular, kNow),
              "a recent single use can outrank old repeated use");

        history_entry const recent_popular{.text = "popular", .uses = 10, .last_used = kNow};
        check(history_score(recent_popular, kNow) > history_score(recent_once, kNow),
              "higher use count wins at equal recency");
    }

    void test_rank_history_orders_by_frecency() {
        std::vector<history_entry> const entries{
          {     .text = "old", .uses = 2, .last_used = kNow - 30 * kDay},
          {  .text = "recent", .uses = 1,             .last_used = kNow},
          {.text = "frequent", .uses = 5,      .last_used = kNow - kDay},
        };
        auto const ranked = rank_history(entries, kNow);
        check(ranked.at(0).text == "frequent", "frequent recent use ranks first");
        check(ranked.at(1).text == "recent", "recent use ranks second");
        check(ranked.at(2).text == "old", "old use ranks last");
    }

    void test_search_uses_fuzzy_then_frecency() {
        std::vector<history_entry> entries{
          {       .text = "git status", .uses = 50,        .last_used = kNow},
          {.text = "git commit -m fix",  .uses = 1, .last_used = kNow - kDay},
        };
        auto const filtered = search_history(entries, "commit", kNow);
        check(filtered.size() == 1 && entries.at(filtered.front()).text == "git commit -m fix",
              "non-matching entries are filtered out");
        auto const ranked = search_history(entries, "", kNow);
        check(ranked.size() == 2 && entries.at(ranked.front()).text == "git status", "empty query ranks by frecency");
    }

    void test_serialize_round_trip_and_validation() {
        std::vector<history_entry> const entries{
          { .text = "first", .uses = 3,        .last_used = kNow},
          {.text = "second", .uses = 1, .last_used = kNow - kDay},
        };
        auto const parsed = deserialize_history(serialize_history(entries));
        check(parsed.has_value(), "valid JSON parses");
        if (parsed) {
            check(parsed->size() == 2, "round trip keeps every entry");
            check(parsed->at(0).text == "first" && parsed->at(0).uses == 3 && parsed->at(0).last_used == kNow,
                  "round trip keeps text, uses and last_used");
        }
        check(!deserialize_history("not json").has_value(), "invalid JSON is rejected");
        check(!deserialize_history(R"([{"text":"x"}])").has_value(), "missing fields are rejected");
    }

    void test_prune_keeps_highest_ranked() {
        std::vector<history_entry> entries{
          { .text = "low", .uses = 1, .last_used = kNow - 30 * kDay},
          {.text = "high", .uses = 5,             .last_used = kNow},
          { .text = "mid", .uses = 1,             .last_used = kNow},
        };
        prune_history(entries, 2, kNow);
        check(entries.size() == 2, "prune trims to the limit");
        check(entries.at(0).text == "high" && entries.at(1).text == "mid", "prune keeps the best entries");
    }

    void test_storage_key_is_stable_and_directory_specific() {
        check(history_storage_key("/tmp/a") == history_storage_key("/tmp/a"), "storage key is stable");
        check(history_storage_key("/tmp/a") != history_storage_key("/tmp/b"), "storage key is per directory");
    }

} // namespace

int main() {
    test_record_and_seed_aggregate_usage();
    test_score_weights_count_and_recency();
    test_rank_history_orders_by_frecency();
    test_search_uses_fuzzy_then_frecency();
    test_serialize_round_trip_and_validation();
    test_prune_keeps_highest_ranked();
    test_storage_key_is_stable_and_directory_specific();
    return failures == 0 ? 0 : 1;
}
