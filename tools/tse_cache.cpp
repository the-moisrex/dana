#include "tse_cache.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <random>
#include <string>
#include <system_error>

namespace dana::tools::tse {

    namespace {

        [[nodiscard]] std::string env_text(char const* name) {
            auto const* value = std::getenv(name); // NOLINT(concurrency-mt-unsafe): read at call time.
            return value == nullptr ? std::string{} : std::string(value);
        }

        [[nodiscard]] std::string trim_copy(std::string_view text) {
            auto const first = text.find_first_not_of(" \t\n\r\f\v");
            if (first == std::string_view::npos) {
                return {};
            }
            auto const last = text.find_last_not_of(" \t\n\r\f\v");
            return std::string(text.substr(first, last - first + 1));
        }

        [[nodiscard]] std::filesystem::path expand_home(std::string const& text) {
            if (text == "~" || text.starts_with("~/")) {
                auto const home = env_text("HOME");
                if (!home.empty()) {
                    return std::filesystem::path(home) / text.substr(text == "~" ? 1 : 2);
                }
            }
            return std::filesystem::path(text);
        }

        [[nodiscard]] std::tm tehran_tm(std::int64_t unix_seconds) noexcept {
            std::time_t const shifted = static_cast<std::time_t>(unix_seconds + 3LL * 3600 + 30LL * 60);
            std::tm           out{};
            ::gmtime_r(&shifted, &out);
            return out;
        }

        [[nodiscard]] bool parse_jalali(std::string_view text, int& year, int& month, int& day) noexcept {
            std::string value(text);
            value.erase(std::remove_if(value.begin(),
                                       value.end(),
                                       [](char c) {
                                           return c == ' ' || c == '\t';
                                       }),
                        value.end());
            auto digits = [](std::string_view part) {
                return !part.empty() && std::all_of(part.begin(), part.end(), [](char c) {
                    return c >= '0' && c <= '9';
                });
            };
            std::string_view y;
            std::string_view m;
            std::string_view d;
            if (value.size() == 10 && (value[4] == '/' || value[4] == '-') && value[7] == value[4]) {
                y = std::string_view(value).substr(0, 4);
                m = std::string_view(value).substr(5, 2);
                d = std::string_view(value).substr(8, 2);
            } else if (value.size() == 8) {
                y = std::string_view(value).substr(0, 4);
                m = std::string_view(value).substr(4, 2);
                d = std::string_view(value).substr(6, 2);
            } else {
                return false;
            }
            if (!digits(y) || !digits(m) || !digits(d)) {
                return false;
            }
            year  = std::stoi(std::string(y));
            month = std::stoi(std::string(m));
            day   = std::stoi(std::string(d));
            return month >= 1 && month <= 12 && day >= 1 && day <= 31;
        }

        [[nodiscard]] std::int64_t civil_days(int year, int month, int day) noexcept {
            year                -= month <= 2 ? 1 : 0;
            long long const era  = (year >= 0 ? year : year - 399) / 400;
            unsigned const  yoe  = static_cast<unsigned>(year - era * 400);
            unsigned const  doy  = static_cast<unsigned>((153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1);
            unsigned const  doe  = yoe * 365 + yoe / 4 - yoe / 100 + doy;
            return static_cast<std::int64_t>(era) * 146'097 + static_cast<std::int64_t>(doe) - 719'468;
        }

        void prune_old_files(std::filesystem::path const& directory) {
            auto const raw = trim_copy(env_text("TSE_CACHE_MAX_AGE_DAYS"));
            if (raw.empty()) {
                return;
            }
            long long days = 0;
            try {
                days = std::stoll(raw);
            } catch (...) {
                return;
            }
            if (days <= 0) {
                return;
            }
            std::error_code ec;
            auto const      cutoff = std::filesystem::file_time_type::clock::now() - std::chrono::hours(24 * days);
            for (auto const& item : std::filesystem::directory_iterator(directory, ec)) {
                if (ec) {
                    return;
                }
                if (!item.is_regular_file(ec)) {
                    continue;
                }
                auto const stamp = item.last_write_time(ec);
                if (!ec && stamp < cutoff) {
                    std::filesystem::remove(item.path(), ec);
                }
            }
        }

    } // namespace

    std::filesystem::path cache_root() {
        auto const override = trim_copy(env_text("TSE_CACHE_DIR"));
        if (!override.empty()) {
            std::error_code ec;
            auto const      absolute = std::filesystem::absolute(expand_home(override), ec);
            return ec ? expand_home(override).lexically_normal() : absolute.lexically_normal();
        }
        auto base = trim_copy(env_text("XDG_CACHE_HOME"));
        if (base.empty()) {
            base = expand_home("~/.cache").string();
        }
        return std::filesystem::path(base) / "tse";
    }

    std::filesystem::path cache_path(std::string_view kind, std::string_view key) {
        return cache_root() / std::filesystem::path(kind) / (std::string(key) + ".json");
    }

    std::optional<cache_entry> cache_read(std::filesystem::path const& path) {
        std::ifstream input(path, std::ios::binary);
        if (!input) {
            return std::nullopt;
        }
        std::string text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        auto        document = json::parse(text, nullptr, false);
        if (document.is_discarded() || !document.is_object()) {
            return std::nullopt;
        }
        auto const version = as_int(pick(document, {"version"}));
        if (!version || *version != tse_cache_version) {
            return std::nullopt;
        }
        auto payload = pick(document, {"payload"});
        if (!payload.is_object() && !payload.is_array()) {
            return std::nullopt;
        }
        cache_entry entry;
        entry.payload                = std::move(payload);
        entry.fetched_at             = scalar_text(pick(document, {"fetched_at"}));
        entry.fetched_at_iso         = scalar_text(pick(document, {"fetched_at_iso"}));
        entry.fetched_at_epoch       = as_int(pick(document, {"fetched_at_epoch"})).value_or(0);
        auto const during            = pick(document, {"fetched_during_session"});
        entry.fetched_during_session = during.is_boolean() && during.get<bool>();
        return entry;
    }

    bool cache_write(std::filesystem::path const& path, json const& payload) {
        auto const now = tehran_now();
        json       document;
        document["version"]                = tse_cache_version;
        document["fetched_at"]             = jalali_stamp(now);
        document["fetched_at_iso"]         = utc_iso_now();
        document["fetched_at_epoch"]       = now;
        document["fetched_during_session"] = market_day_active(now);
        document["payload"]                = payload;

        auto const      directory = path.parent_path();
        std::error_code ec;
        std::filesystem::create_directories(directory, ec);
        if (ec) {
            return false;
        }
        static std::atomic<unsigned long long> counter{0};
        auto const temp = directory / std::format(".tmp-{}-{}.json", std::random_device{}(), counter.fetch_add(1));
        {
            std::ofstream output(temp, std::ios::binary | std::ios::trunc);
            if (!output) {
                return false;
            }
            output << document.dump();
            if (!output) {
                output.close();
                std::filesystem::remove(temp, ec);
                return false;
            }
        }
        std::filesystem::rename(temp, path, ec);
        if (ec) {
            std::filesystem::remove(temp, ec);
            return false;
        }
        return true;
    }

    std::string utc_iso_now() {
        auto const        now     = std::chrono::system_clock::now();
        std::time_t const seconds = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
        std::tm           tm{};
        ::gmtime_r(&seconds, &tm);
        return std::format(
          "{:04d}-{:02d}-{:02d}T{:02d}:{:02d}:{:02d}+00:00",
          tm.tm_year + 1900,
          tm.tm_mon + 1,
          tm.tm_mday,
          tm.tm_hour,
          tm.tm_min,
          tm.tm_sec);
    }

    std::int64_t cache_age(cache_entry const& entry, std::int64_t now) {
        if (entry.fetched_at_epoch <= 0) {
            return std::numeric_limits<std::int64_t>::max();
        }
        auto const age = now - entry.fetched_at_epoch;
        return age > 0 ? age : 0;
    }

    bool cache_fresh(cache_entry const& entry, std::int64_t ttl_seconds, std::int64_t now) {
        return entry.fetched_at_epoch > 0 && cache_age(entry, now) <= ttl_seconds;
    }

    std::int64_t days_between_jalali(std::string_view from, std::string_view to) {
        int fy = 0;
        int fm = 0;
        int fd = 0;
        int ty = 0;
        int tm = 0;
        int td = 0;
        if (!parse_jalali(from, fy, fm, fd) || !parse_jalali(to, ty, tm, td)) {
            return 0;
        }
        auto const f = jalali_to_gregorian(fy, fm, fd);
        auto const t = jalali_to_gregorian(ty, tm, td);
        return civil_days(t.year, t.month, t.day) - civil_days(f.year, f.month, f.day);
    }

    std::string jalali_date_today(std::int64_t now) {
        auto const tm = tehran_tm(now);
        auto const j  = gregorian_to_jalali(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
        return std::format("{}/{:02d}/{:02d}", j.year, j.month, j.day);
    }

    bool same_tehran_day(std::int64_t a, std::int64_t b) noexcept {
        auto const ta = tehran_tm(a);
        auto const tb = tehran_tm(b);
        return ta.tm_year == tb.tm_year && ta.tm_mon == tb.tm_mon && ta.tm_mday == tb.tm_mday;
    }

    bool market_day_active(std::int64_t now) noexcept {
        auto const tm      = tehran_tm(now);
        int const  wd      = tm.tm_wday;                                          // 0=Sunday .. 6=Saturday
        bool const day_ok  = wd == 6 || wd == 0 || wd == 1 || wd == 2 || wd == 3; // Sat..Wed
        int const  minutes = tm.tm_hour * 60 + tm.tm_min;
        return day_ok && minutes >= 9 * 60 && minutes < 15 * 60;
    }

    std::optional<cache_entry> read_part(std::string_view kind, std::string_view key) {
        return cache_read(cache_path(kind, key));
    }

    bool write_part(std::string_view kind, std::string_view key, json const& payload) {
        auto const path = cache_path(kind, key);
        if (kind.starts_with("intraday/") || kind.starts_with("books/")) {
            prune_old_files(path.parent_path());
        }
        return cache_write(path, payload);
    }

    std::optional<history_cache> read_history_cache(std::string const& code) {
        auto entry = read_market_part(code, "history");
        if (!entry) {
            return std::nullopt;
        }
        history_cache cache;
        cache.rows = pick(entry->payload, {"rows"});
        if (!cache.rows.is_array()) {
            cache.rows = json::array();
        }
        cache.newest_date            = scalar_text(pick(entry->payload, {"newest_date"}));
        auto const complete          = pick(entry->payload, {"complete"});
        cache.complete               = complete.is_boolean() && complete.get<bool>();
        cache.fetched_at             = entry->fetched_at;
        cache.fetched_at_epoch       = entry->fetched_at_epoch;
        cache.fetched_during_session = entry->fetched_during_session;
        return cache;
    }

    bool write_history_cache(std::string const& code, history_cache const& cache) {
        json payload;
        payload["rows"]        = cache.rows;
        payload["newest_date"] = cache.newest_date;
        payload["complete"]    = cache.complete;
        return write_market_part(code, "history", payload);
    }

    json merge_history_rows(json const& cached, json const& fetched) {
        std::map<std::string, json> by_date;
        auto                        add = [&by_date](json const& rows) {
            if (!rows.is_array()) {
                return;
            }
            for (auto const& row : rows) {
                if (!row.is_object()) {
                    continue;
                }
                auto const date = scalar_text(pick(row, {"date"}));
                if (date.empty()) {
                    continue;
                }
                by_date[date] = row;
            }
        };
        add(cached);
        add(fetched);
        json out = json::array();
        for (auto& [date, row] : by_date) {
            (void) date;
            out.push_back(std::move(row));
        }
        return out;
    }

    json trim_history_rows(json const& rows, int days) {
        if (!rows.is_array() || days <= 0 || rows.size() <= static_cast<std::size_t>(days)) {
            return rows;
        }
        json out = json::array();
        for (std::size_t i = rows.size() - static_cast<std::size_t>(days); i < rows.size(); ++i) {
            out.push_back(rows[i]);
        }
        return out;
    }

    history_plan plan_history(
      std::optional<history_cache> const& cache,
      std::optional<cache_entry> const&   flow,
      std::optional<cache_entry> const&   adjustments,
      history_request const&              request,
      std::string const&                  latest_session,
      std::int64_t                        now) {
        history_plan plan;
        plan.have_cache = cache && cache->rows.is_array() && !cache->rows.empty();
        plan.final      = !market_day_active(now);

        if (request.no_cache) {
            plan.fetch_history     = true;
            plan.fetch_days        = request.days;
            plan.fetch_flow        = true;
            plan.fetch_adjustments = request.adjusted;
            return plan;
        }

        auto const newest = plan.have_cache ? cache->newest_date : std::string{};
        plan.covered      = plan.have_cache && !latest_session.empty() && newest >= latest_session;

        bool skip = false;
        if (plan.covered && !request.refresh) {
            if (plan.final) {
                skip = !cache->fetched_during_session;
            } else {
                skip = cache->fetched_at_epoch > 0 && now - cache->fetched_at_epoch < live_ttl_seconds;
            }
        }

        if (!request.offline && !skip) {
            plan.fetch_history = true;
            if (!plan.have_cache) {
                plan.fetch_days = request.days;
            } else if (request.days == 0 && !cache->complete) {
                plan.fetch_days = 0;
            } else {
                auto const gap   = latest_session.empty() ? 0 : days_between_jalali(newest, latest_session);
                auto       delta = static_cast<int>(std::max<std::int64_t>(0, gap)) + 5;
                if (gap > 400) {
                    delta = 0;
                }
                if (request.days > 0 && cache->rows.size() < static_cast<std::size_t>(request.days)) {
                    delta = std::max(delta, request.days);
                }
                plan.fetch_days = delta;
            }
            if (request.refresh) {
                plan.fetch_days = request.days;
            }
        }

        if (request.offline) {
            plan.fetch_history     = false;
            plan.fetch_flow        = false;
            plan.fetch_adjustments = false;
            return plan;
        }

        auto flow_newest = std::string{};
        if (flow) {
            flow_newest = scalar_text(pick(flow->payload, {"newest_date"}));
        }
        bool const flow_lag = !plan.have_cache || flow_newest < newest;
        plan.fetch_flow =
          request.refresh || !flow || plan.fetch_history || (flow_lag && !cache_fresh(*flow, flow_ttl_seconds, now));

        bool const adjustments_stale = !adjustments || !cache_fresh(*adjustments, adjustments_ttl_seconds, now);
        plan.fetch_adjustments       = request.adjusted && (request.refresh || plan.fetch_history || adjustments_stale);
        return plan;
    }

} // namespace dana::tools::tse
