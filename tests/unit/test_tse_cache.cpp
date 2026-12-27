#include "../../toolkit/tse_cache.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <print>
#include <string>

namespace tse = dana::toolkit::tse;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    void test_days_between_jalali() {
        check(tse::days_between_jalali("1404/01/01", "1404/01/01") == 0, "same jalali day");
        check(tse::days_between_jalali("1404/01/01", "1404/01/02") == 1, "next jalali day");
        check(tse::days_between_jalali("1404/01/31", "1404/02/01") == 1, "month boundary");
        check(tse::days_between_jalali("1403/12/29", "1404/01/01") == 2, "year boundary");
        check(tse::days_between_jalali("1404/01/02", "1404/01/01") == -1, "reverse is negative");
        check(tse::days_between_jalali("bogus", "1404/01/01") == 0, "invalid input is zero");
    }

    void test_merge_history_rows() {
        auto const cached  = tse::json::parse(R"([{"date":"1404/01/01","close":1},{"date":"1404/01/02","close":2}])");
        auto const fetched = tse::json::parse(R"([{"date":"1404/01/02","close":20},{"date":"1404/01/03","close":3}])");
        auto const merged  = tse::merge_history_rows(cached, fetched);
        check(merged.is_array() && merged.size() == 3, "merge dedups by date");
        check(merged[1]["date"] == "1404/01/02" && merged[1]["close"] == 20, "fetched row wins");
        check(merged[2]["date"] == "1404/01/03", "rows stay sorted");
    }

    void test_trim_history_rows() {
        auto const rows = tse::json::parse(R"([{"date":"1"},{"date":"2"},{"date":"3"},{"date":"4"}])");
        auto const last = tse::trim_history_rows(rows, 2);
        check(last.size() == 2 && last[0]["date"] == "3" && last[1]["date"] == "4", "trim keeps the newest rows");
        check(tse::trim_history_rows(rows, 0).size() == 4, "zero days keeps everything");
        check(tse::trim_history_rows(rows, 9).size() == 4, "oversized window keeps everything");
    }

    tse::history_cache make_cache(std::string newest, std::size_t rows, bool during_session, std::int64_t when) {
        tse::history_cache cache;
        cache.rows = tse::json::array();
        for (std::size_t i = 0; i < rows; ++i) {
            cache.rows.push_back(tse::json{
              {"date", newest},
            });
        }
        cache.newest_date            = std::move(newest);
        cache.complete               = true;
        cache.fetched_at_epoch       = when;
        cache.fetched_during_session = during_session;
        return cache;
    }

    void test_plan_history() {
        std::int64_t const now = 1'700'000'000;

        tse::history_request request;
        request.days = 30;

        {
            auto const plan = tse::plan_history(std::nullopt, std::nullopt, std::nullopt, request, "1404/01/10", now);
            check(plan.fetch_history && plan.fetch_days == 30, "no cache seeds the requested window");
            check(plan.fetch_flow && plan.fetch_adjustments, "no cache fetches flow and adjustments");
        }

        {
            auto       cache = make_cache("1404/01/10", 40, false, now - 100);
            auto const plan  = tse::plan_history(cache, std::nullopt, std::nullopt, request, "1404/01/10", now);
            check(!plan.fetch_history, "covered and finalized cache is reused");
        }

        {
            auto cache      = make_cache("1404/01/10", 40, false, now - 100);
            request.refresh = true;
            auto const plan = tse::plan_history(cache, std::nullopt, std::nullopt, request, "1404/01/10", now);
            check(plan.fetch_history && plan.fetch_days == 30, "--refresh refetches the requested window");
            request.refresh = false;
        }

        {
            auto cache      = make_cache("1404/01/10", 40, false, now - 100);
            request.offline = true;
            auto const plan = tse::plan_history(cache, std::nullopt, std::nullopt, request, "1404/01/10", now);
            check(!plan.fetch_history && !plan.fetch_flow && !plan.fetch_adjustments, "--offline never fetches");
            request.offline = false;
        }

        {
            auto       cache = make_cache("1404/01/08", 40, false, now - 100);
            auto const plan  = tse::plan_history(cache, std::nullopt, std::nullopt, request, "1404/01/10", now);
            check(plan.fetch_history && plan.fetch_days >= 7, "a gap fetches a small delta");
            check(plan.fetch_history && plan.fetch_days < 30, "a gap does not refetch the whole window");
        }

        {
            auto cache       = make_cache("1404/01/10", 40, false, now - 100);
            request.no_cache = true;
            auto const plan  = tse::plan_history(cache, std::nullopt, std::nullopt, request, "1404/01/10", now);
            check(plan.fetch_history && plan.fetch_days == 30, "--no-cache ignores the cache");
            request.no_cache = false;
        }
    }

    void test_cache_roundtrip() {
        auto const root = std::filesystem::temp_directory_path() / "dana-tse-cache-test";
        std::filesystem::remove_all(root);
        ::setenv("TSE_CACHE_DIR", root.c_str(), 1);

        auto const path = tse::cache_path("market/123", "history");
        check(path == root / "market" / "123" / "history.json", "cache path layout");

        check(!tse::cache_read(path).has_value(), "missing file reads as empty");
        check(tse::cache_write(path,
                               tse::json{
                                 {"rows", tse::json::array()},
        }),
              "cache write succeeds");

        auto const entry = tse::cache_read(path);
        check(entry.has_value(), "cache read round-trips");
        check(entry && entry->payload.contains("rows"), "payload survives");
        check(entry && entry->fetched_at_epoch > 0, "timestamp recorded");

        // A file with a different version is ignored.
        {
            std::FILE* file = std::fopen(path.c_str(), "wb");
            if (file != nullptr) {
                std::fputs(R"({"version":999,"payload":{}})", file);
                std::fclose(file);
            }
            check(!tse::cache_read(path).has_value(), "version mismatch is ignored");
        }

        ::unsetenv("TSE_CACHE_DIR");
        std::filesystem::remove_all(root);
    }

} // namespace

int main() {
    test_days_between_jalali();
    test_merge_history_rows();
    test_trim_history_rows();
    test_plan_history();
    test_cache_roundtrip();
    if (failures != 0) {
        std::println(stderr, "test_tse_cache: {} failure(s)", failures);
        return 1;
    }
    return 0;
}
