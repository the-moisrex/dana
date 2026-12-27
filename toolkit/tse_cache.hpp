#pragma once

// On-disk cache for the native TSETMC tools. Every `.tse*` collector reads
// these parts instead of refetching the whole dataset: the daily history is
// merged by date and only the gap since the newest cached session is fetched.

#include "tse_common.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace dana::toolkit::tse {

    inline constexpr int tse_cache_version = 1;

    inline constexpr std::int64_t live_ttl_seconds        = std::int64_t{5} * 60;
    inline constexpr std::int64_t flow_ttl_seconds        = std::int64_t{60} * 60;
    inline constexpr std::int64_t adjustments_ttl_seconds = std::int64_t{24} * 60 * 60;
    inline constexpr std::int64_t economy_ttl_seconds     = std::int64_t{24} * 60 * 60;
    inline constexpr std::int64_t currencies_ttl_seconds  = std::int64_t{6} * 60 * 60;
    inline constexpr std::int64_t statistics_ttl_seconds  = std::int64_t{60} * 60;
    inline constexpr std::int64_t limits_ttl_seconds      = std::int64_t{60} * 60;

    struct [[nodiscard]] cache_options {
        bool refresh  = false;
        bool no_cache = false;
        bool offline  = false;
    };

    struct [[nodiscard]] cache_entry {
        json         payload;
        std::string  fetched_at;
        std::string  fetched_at_iso;
        std::int64_t fetched_at_epoch       = 0;
        bool         fetched_during_session = false;
    };

    [[nodiscard]] std::filesystem::path cache_root();
    [[nodiscard]] std::filesystem::path cache_path(std::string_view kind, std::string_view key);

    [[nodiscard]] std::optional<cache_entry> cache_read(std::filesystem::path const& path);
    [[nodiscard]] bool                       cache_write(std::filesystem::path const& path, json const& payload);
    [[nodiscard]] std::string                utc_iso_now();
    [[nodiscard]] std::int64_t               cache_age(cache_entry const& entry, std::int64_t now);
    [[nodiscard]] bool cache_fresh(cache_entry const& entry, std::int64_t ttl_seconds, std::int64_t now);

    // Jalali `YYYY/MM/DD` helpers.
    [[nodiscard]] std::int64_t days_between_jalali(std::string_view from, std::string_view to);
    [[nodiscard]] std::string  jalali_date_today(std::int64_t now);
    // True when both instants fall on the same Tehran calendar day.
    [[nodiscard]] bool same_tehran_day(std::int64_t a, std::int64_t b) noexcept;
    // True while the current trading day's rows may still change (09:00-15:00
    // Tehran, Sat-Wed). The 15:00 cutoff is conservative: ETFs and fixed-income
    // instruments trade later than the 12:30 stock close.
    [[nodiscard]] bool market_day_active(std::int64_t now) noexcept;

    // ---------------------------------------------------------------- parts

    [[nodiscard]] std::optional<cache_entry> read_part(std::string_view kind, std::string_view key);
    [[nodiscard]] bool write_part(std::string_view kind, std::string_view key, json const& payload);

    [[nodiscard]] inline std::optional<cache_entry> read_market_part(std::string const& code, std::string_view part) {
        return read_part("market/" + code, part);
    }

    [[nodiscard]] inline bool write_market_part(std::string const& code, std::string_view part, json const& payload) {
        return write_part("market/" + code, part, payload);
    }

    // ---------------------------------------------------------------- history

    struct [[nodiscard]] history_cache {
        json         rows;
        std::string  newest_date;
        bool         complete = false;
        std::string  fetched_at;
        std::int64_t fetched_at_epoch       = 0;
        bool         fetched_during_session = false;
    };

    [[nodiscard]] std::optional<history_cache> read_history_cache(std::string const& code);
    [[nodiscard]] bool                         write_history_cache(std::string const& code, history_cache const& cache);

    [[nodiscard]] json merge_history_rows(json const& cached, json const& fetched);
    [[nodiscard]] json trim_history_rows(json const& rows, int days);

    struct [[nodiscard]] history_request {
        int  days     = 0;
        bool adjusted = true;
        bool refresh  = false;
        bool offline  = false;
        bool no_cache = false;
    };

    struct [[nodiscard]] history_plan {
        bool fetch_history     = false;
        int  fetch_days        = 0; // 0 means the full history
        bool fetch_flow        = false;
        bool fetch_adjustments = false;
        bool have_cache        = false;
        bool covered           = false;
        bool final             = false;
    };

    [[nodiscard]] history_plan plan_history(
      std::optional<history_cache> const& cache,
      std::optional<cache_entry> const&   flow,
      std::optional<cache_entry> const&   adjustments,
      history_request const&              request,
      std::string const&                  latest_session,
      std::int64_t                        now);

} // namespace dana::toolkit::tse
