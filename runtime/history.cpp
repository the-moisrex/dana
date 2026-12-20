#include "history.hpp"

#include "../core/sanitize.hpp"
#include "../core/state.hpp"
#include "../core/strings.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <format>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <unistd.h>
#include <cstdint>

namespace dana {

    namespace {

        using nlohmann::json;

        std::string now_iso(std::chrono::system_clock::time_point when) {
            auto const value = std::chrono::system_clock::to_time_t(when);
            std::tm    local{};
            localtime_r(&value, &local);
            std::array<char, 32> buffer{};
            std::strftime(buffer.data(), buffer.size(), "%Y-%m-%dT%H:%M:%S", &local);
            return {buffer.data()};
        }

        std::string join_emitted(std::span<stored_segment const> segments, bool& any_redacted) {
            std::string body;
            any_redacted = false;
            for (auto const& segment : segments) {
                if (!segment.emitted) {
                    continue;
                }
                if (dana::text::append_block(body, segment.text)) {
                    any_redacted = any_redacted || segment.redacted;
                }
            }
            return body;
        }

        // The chain-state fold: `append` keeps the context and adds a blank-line
        // separated block, `replace` discards it, and the rest leave it untouched.
        void apply_merge(std::string& text, bool& redacted, bool& legend_done, stored_segment const& segment) {
            if (segment.merge == "append") {
                if (dana::text::append_block(text, segment.text)) {
                    redacted = redacted || segment.redacted;
                }
                return;
            }
            if (segment.merge == "replace") {
                std::string_view const block = dana::text::strip_newlines(segment.text);
                text                         = std::string(block);
                if (!text.empty()) {
                    text += '\n';
                }
                redacted    = segment.redacted;
                legend_done = false;
                return;
            }
            if (segment.merge == "clear") {
                text.clear();
                redacted    = false;
                legend_done = false;
            }
            // passthrough / skip: nothing happened to the context.
        }

        std::vector<std::string> parse_string_array(std::string_view raw) {
            std::vector<std::string> out;
            if (raw.empty()) {
                return out;
            }
            json parsed = json::parse(raw, nullptr, false);
            if (parsed.is_discarded() || !parsed.is_array()) {
                return out;
            }
            for (auto const& item : parsed) {
                if (item.is_string()) {
                    out.push_back(item.get<std::string>());
                }
            }
            return out;
        }

        stored_segment to_segment(state::segment_record const& record) {
            stored_segment segment;
            segment.index          = record.index;
            segment.name           = record.name;
            segment.role           = record.role;
            segment.args           = parse_string_array(record.args);
            segment.body           = parse_string_array(record.body);
            segment.merge          = record.merge;
            segment.status         = record.status;
            segment.text           = record.text;
            segment.input          = record.input;
            segment.emitted        = record.emitted;
            segment.redacted       = record.redacted;
            segment.original_bytes = record.original_bytes;
            return segment;
        }

        stored_run to_run(state::turn_record const& turn, std::vector<state::segment_record> const& segments) {
            stored_run run;
            run.id            = turn.id;
            run.ts            = turn.ts;
            run.started       = turn.started;
            run.argv          = parse_string_array(turn.argv);
            run.cwd           = turn.cwd;
            run.git_root      = turn.git_root;
            run.parent        = turn.parent_id;
            run.agent         = turn.agent;
            run.terminal.sid  = turn.terminal_sid;
            run.terminal.tty  = turn.terminal_tty;
            run.terminal.key  = turn.terminal_key;
            run.exit_code     = static_cast<std::size_t>(turn.exit_code < 0 ? 0 : turn.exit_code);
            run.finished      = turn.finished;
            run.redacted      = turn.redacted;
            run.incomplete    = turn.incomplete;
            run.output_bytes  = turn.output_bytes;
            // A virtual path: the run is a database row now, but the display and
            // save helpers still want a stable, id-named location.
            run.path          = runs_dir().empty() ? std::filesystem::path{} : runs_dir() / (turn.id + ".md");
            std::size_t bytes = 64;
            for (auto const& record : segments) {
                run.segments.push_back(to_segment(record));
                bytes += record.text.size() + record.input.size() + 64;
            }
            run.bytes = bytes;
            return run;
        }

        std::optional<stored_run> load_turn_run(std::string_view id) {
            std::string error;
            auto        turn = state::load_turn(id, error);
            if (!turn) {
                return std::nullopt;
            }
            auto segments = state::turn_segments(turn->id, error);
            return to_run(*turn, segments);
        }

        std::vector<state::turn_record> all_turns() {
            std::string error;
            return state::list_turns(state::turn_filter{}, error);
        }

    } // namespace

    std::filesystem::path root() {
        return state::root();
    }

    std::filesystem::path runs_dir() {
        auto const base = root();
        if (base.empty()) {
            return {};
        }
        return base / "runs";
    }

    std::string display_path(std::filesystem::path const& file) {
        std::error_code ec;
        auto const      cwd = std::filesystem::current_path(ec);
        if (ec) {
            return file.string();
        }
        auto const relative = std::filesystem::relative(file, cwd, ec);
        if (ec || relative.empty() || relative.native().starts_with("..")) {
            return file.string();
        }
        return relative.string();
    }

    bool enabled() {
        auto const* raw = std::getenv("PROMPT_HISTORY");
        if (raw == nullptr) {
            return true;
        }
        std::string value(raw);
        std::ranges::transform(value, value.begin(), [](std::uint8_t c) {
            return static_cast<char>(std::tolower(c));
        });
        return !(value.empty() || value == "0" || value == "off" || value == "false" || value == "no");
    }

    bool record_inner() {
        auto const* raw = std::getenv("PROMPT_HISTORY_INNER");
        if (raw == nullptr) {
            return true;
        }
        std::string value(raw);
        std::ranges::transform(value, value.begin(), [](std::uint8_t c) {
            return static_cast<char>(std::tolower(c));
        });
        return !(value == "0" || value == "off" || value == "false" || value == "no");
    }

    std::vector<std::filesystem::path> run_files() {
        std::vector<std::filesystem::path> files;
        auto const                         dir = runs_dir();
        if (dir.empty()) {
            return files;
        }
        for (auto const& turn : all_turns()) {
            files.push_back(dir / (turn.id + ".md"));
        }
        return files;
    }

    std::vector<std::string> run_ids() {
        std::vector<std::string> ids;
        for (auto const& turn : all_turns()) {
            ids.push_back(turn.id);
        }
        return ids;
    }

    std::optional<stored_run> load(std::filesystem::path const& file) {
        return load_turn_run(file.stem().string());
    }

    std::vector<stored_run> load_all() {
        std::vector<stored_run> runs;
        std::string             error;
        for (auto const& turn : all_turns()) {
            auto segments = state::turn_segments(turn.id, error);
            runs.push_back(to_run(turn, segments));
        }
        return runs;
    }

    std::optional<stored_run> find_by_id(std::string_view key) {
        for (auto const& turn : all_turns()) {
            if (key.empty() || turn.id.starts_with(key)) {
                return load_turn_run(turn.id);
            }
        }
        return std::nullopt;
    }

    std::optional<stored_run> find_by_rank(std::size_t rank) {
        if (rank == 0) {
            return std::nullopt;
        }
        auto const turns = all_turns();
        if (rank > turns.size()) {
            return std::nullopt;
        }
        return load_turn_run(turns[rank - 1].id);
    }

    bool in_terminal(stored_run const& run, terminal::id const& who) {
        return terminal::same(run.terminal, who);
    }

    std::optional<stored_run> find_last_in(terminal::id const& who) {
        if (who.empty()) {
            return std::nullopt;
        }
        for (auto const& turn : all_turns()) {
            stored_run marker;
            marker.terminal.sid = turn.terminal_sid;
            marker.terminal.tty = turn.terminal_tty;
            marker.terminal.key = turn.terminal_key;
            if (in_terminal(marker, who)) {
                return load_turn_run(turn.id);
            }
        }
        return std::nullopt;
    }

    std::optional<stored_run> find_rank_in(terminal::id const& who, std::size_t rank) {
        if (who.empty() || rank == 0) {
            return std::nullopt;
        }
        std::size_t seen = 0;
        for (auto const& turn : all_turns()) {
            stored_run marker;
            marker.terminal.sid = turn.terminal_sid;
            marker.terminal.tty = turn.terminal_tty;
            marker.terminal.key = turn.terminal_key;
            if (!in_terminal(marker, who)) {
                continue;
            }
            if (++seen < rank) {
                continue;
            }
            return load_turn_run(turn.id);
        }
        return std::nullopt;
    }

    std::string final_output(stored_run const& run) {
        bool        redacted = false;
        std::string body     = join_emitted(run.segments, redacted);
        if (redacted && !body.empty()) {
            return std::string(sanitize::kRedactionLegend) + "\n" + body;
        }
        return body;
    }

    std::string barrier_input(stored_run const& run, std::size_t index) {
        // The exact input is stored on the segment that received it (stdin,
        // --head, an elided context): when it is there, it already carries
        // whatever legend applied, so return it untouched.
        for (auto const& segment : run.segments) {
            if (segment.index == index && !segment.input.empty()) {
                return segment.input;
            }
        }

        std::string text;
        bool        redacted    = false;
        bool        legend_done = false;
        for (auto const& segment : run.segments) {
            if (segment.index >= index) {
                break;
            }
            apply_merge(text, redacted, legend_done, segment);
        }
        if (redacted && !legend_done && !text.empty()) {
            return std::string(sanitize::kRedactionLegend) + "\n\n" + text;
        }
        return text;
    }

    std::optional<std::chrono::seconds> parse_duration(std::string_view text) {
        if (text.empty()) {
            return std::nullopt;
        }
        std::size_t   i     = 0;
        std::uint64_t value = 0;
        while (i < text.size() && std::isdigit(static_cast<std::uint8_t>(text[i])) != 0) {
            value = (value * 10) + static_cast<std::uint64_t>(text[i] - '0');
            ++i;
        }
        if (i == 0) {
            return std::nullopt;
        }
        std::string unit(text.substr(i));
        std::ranges::transform(unit, unit.begin(), [](std::uint8_t c) {
            return static_cast<char>(std::tolower(c));
        });
        std::uint64_t multiplier = 86'400; // a bare number is days
        if (unit.empty() || unit == "d") {
            multiplier = 86'400;
        } else if (unit == "s") {
            multiplier = 1;
        } else if (unit == "m") {
            multiplier = 60;
        } else if (unit == "h") {
            multiplier = 3600;
        } else if (unit == "w") {
            multiplier = 7ULL * 86'400;
        } else {
            return std::nullopt;
        }
        return std::chrono::seconds{static_cast<std::int64_t>(value * multiplier)};
    }

    std::optional<std::uintmax_t> parse_size(std::string_view text) {
        if (text.empty()) {
            return std::nullopt;
        }
        std::size_t    i     = 0;
        std::uintmax_t value = 0;
        while (i < text.size() && std::isdigit(static_cast<std::uint8_t>(text[i])) != 0) {
            value = (value * 10) + static_cast<std::uintmax_t>(text[i] - '0');
            ++i;
        }
        if (i == 0) {
            return std::nullopt;
        }
        std::string unit(text.substr(i));
        std::ranges::transform(unit, unit.begin(), [](std::uint8_t c) {
            return static_cast<char>(std::tolower(c));
        });
        if (!unit.empty() && unit.ends_with('b')) {
            unit.pop_back();
        }
        if (!unit.empty() && unit.ends_with('i')) {
            unit.pop_back();
        }
        std::uintmax_t multiplier = 1;
        if (unit.empty()) {
            multiplier = 1;
        } else if (unit == "k") {
            multiplier = 1024;
        } else if (unit == "m") {
            multiplier = 1024ULL * 1024;
        } else if (unit == "g") {
            multiplier = 1024ULL * 1024 * 1024;
        } else if (unit == "t") {
            multiplier = 1024ULL * 1024 * 1024 * 1024;
        } else {
            return std::nullopt;
        }
        return value * multiplier;
    }

    std::size_t keep_runs() {
        if (char const* raw = std::getenv("PROMPT_HISTORY_KEEP"); raw != nullptr && *raw != '\0') {
            try {
                return static_cast<std::size_t>(std::stoull(raw));
            } catch (...) { // NOLINT(bugprone-empty-catch) — a bad override keeps the default
            }
        }
        return 1000;
    }

    std::uintmax_t keep_bytes() {
        if (char const* raw = std::getenv("PROMPT_HISTORY_SIZE"); raw != nullptr && *raw != '\0') {
            if (auto size = parse_size(raw)) {
                return *size;
            }
        }
        return 256ULL * 1024 * 1024;
    }

    bool auto_prune() {
        char const* raw = std::getenv("PROMPT_HISTORY_PRUNE");
        if (raw == nullptr) {
            return true;
        }
        std::string value(raw);
        std::ranges::transform(value, value.begin(), [](std::uint8_t c) {
            return static_cast<char>(std::tolower(c));
        });
        return !(value == "0" || value == "off" || value == "false" || value == "no");
    }

    void prune(std::filesystem::path const& keep) {
        if (!auto_prune()) {
            return;
        }
        // Retention works on whole sessions (a CLI run is a one-turn session, an
        // interactive conversation is one session with many turns). The newest
        // `keep_runs()` sessions survive; older ones are deleted with their turns.
        (void) keep;
        std::string error;
        auto const  max_runs = keep_runs();
        if (max_runs == 0) {
            return;
        }
        (void) state::purge(0, max_runs, error);
    }

    recorder::recorder(info const& run_info) : info_(run_info) {
        // Qualified: the unqualified `enabled()` inside a member would resolve to
        // the member function of the same name (which just returns `active_`).
        active_ = dana::enabled();
        if (active_ && run_info.inner && !record_inner()) {
            active_ = false;
        }
        if (active_ && root().empty()) {
            active_ = false;
        }
        if (!active_) {
            return;
        }
        started_ = std::chrono::system_clock::now();
        id_      = state::make_id();
    }

    recorder::~recorder() = default;

    void recorder::open() {
        if (!active_ || opened_) {
            return;
        }
        opened_ = true;

        std::string error;
        auto const  ts = static_cast<std::int64_t>(std::chrono::system_clock::to_time_t(started_));

        json terminal_meta{
          {"sid", info_.terminal.sid},
          {"tty", info_.terminal.tty},
        };
        if (!info_.terminal.key.empty()) {
            terminal_meta["key"] = info_.terminal.key;
        }
        json meta{
          {"git_root",               info_.git_root.string()},
          {     "tty",                             info_.tty},
          {     "pid", static_cast<std::int64_t>(::getpid())},
          {"terminal",              std::move(terminal_meta)},
        };

        state::session_record session;
        session.id        = id_;
        session.kind      = "cli";
        session.directory = info_.cwd.string();
        std::string title_input;
        for (std::size_t index = 1; index < info_.argv.size(); ++index) {
            if (!title_input.empty()) {
                title_input += ' ';
            }
            title_input += info_.argv[index];
        }
        session.title        = text::title_from_input(title_input);
        session.metadata     = meta.dump();
        session.time_created = ts;
        session.time_updated = ts;

        // A child run can join an already-open session (the TUI/ACP process
        // exports PROMPT_SESSION) instead of starting a one-turn session.
        std::string session_id = id_;
        bool        joined     = false;
        if (char const* raw = std::getenv("PROMPT_SESSION"); raw != nullptr && *raw != '\0') {
            std::string probe;
            if (auto existing = state::load_session(raw, probe)) {
                session_id = existing->id;
                joined     = true;
            }
        }

        std::int64_t seq    = 1;
        std::string  parent = info_.parent;
        if (joined) {
            auto const turns = state::session_turns(session_id, error);
            seq              = static_cast<std::int64_t>(turns.size()) + 1;
            if (parent.empty() && !turns.empty()) {
                parent = turns.back().id;
            }
        }

        state::turn_record turn;
        turn.id           = id_;
        turn.session_id   = session_id;
        turn.parent_id    = parent;
        turn.seq          = seq;
        turn.ts           = ts;
        turn.kind         = "chain";
        turn.argv         = json(info_.argv).dump();
        turn.started      = now_iso(started_);
        turn.cwd          = info_.cwd.string();
        turn.git_root     = info_.git_root.string();
        turn.terminal_sid = info_.terminal.sid;
        turn.terminal_tty = info_.terminal.tty;
        turn.terminal_key = info_.terminal.key;
        turn.finished     = false;
        turn.time_created = ts;
        turn.time_updated = ts;

        bool ok = true;
        if (joined) {
            auto existing = state::load_session(session_id, error);
            if (existing) {
                existing->time_updated = ts;
                ok                     = state::update_session(*existing, error);
            } else {
                ok = false;
            }
        } else {
            ok = state::create_session(session, error);
        }
        if (ok) {
            ok = state::append_turn(turn, error);
        }
        if (!ok) {
            active_ = false;
        }
    }

    std::string recorder::replay(std::size_t count, bool& redacted_out) const {
        std::string text;
        bool        redacted    = false;
        bool        legend_done = false;
        for (std::size_t i = 0; i < count && i < recorded_.size(); ++i) {
            apply_merge(text, redacted, legend_done, recorded_[i]);
        }
        redacted_out = redacted;
        return text;
    }

    void recorder::segment(stored_segment record, std::string_view barrier_input) {
        if (!active_) {
            return;
        }
        open();
        if (!active_) {
            return;
        }

        auto clean_args = [](text::string_views args) {
            std::vector<std::string> out;
            out.reserve(args.size());
            for (auto const& arg : args) {
                out.push_back(sanitize::sanitize(arg).text);
            }
            return out;
        };
        record.args = clean_args(record.args);
        record.body = clean_args(record.body);

        std::string body      = std::move(record.text);
        record.original_bytes = body.size();
        std::size_t const cap = [] {
            if (char const* raw = std::getenv("PROMPT_HISTORY_MAX_BYTES"); raw != nullptr && *raw != '\0') {
                if (auto size = parse_size(raw)) {
                    return *size;
                }
            }
            return std::size_t{4} * 1024 * 1024;
        }();
        if (body.size() > cap) {
            std::size_t const head    = cap * 2 / 3;
            std::size_t const tail    = cap - head;
            std::string       elided  = body.substr(0, head);
            elided                   += std::format("\n…[prompt history: {} bytes elided]…\n", body.size() - cap);
            elided                   += body.substr(body.size() - tail);
            body                      = std::move(elided);
        }

        std::string input;
        if (record.role == "sink" && !barrier_input.empty()) {
            bool        redacted = false;
            std::string expected = replay(recorded_.size(), redacted);
            if (redacted && !expected.empty()) {
                expected = std::string(sanitize::kRedactionLegend) + "\n\n" + expected;
            }
            if (barrier_input != expected) {
                input = std::string(barrier_input);
            }
        }

        state::segment_record stored;
        stored.turn_id        = id_;
        stored.index          = record.index;
        stored.name           = record.name;
        stored.role           = record.role;
        stored.args           = json(record.args).dump();
        stored.body           = json(record.body).dump();
        stored.merge          = record.merge;
        stored.status         = record.status;
        stored.text           = body;
        stored.input          = input;
        stored.emitted        = record.emitted;
        stored.redacted       = record.redacted;
        stored.original_bytes = record.original_bytes;

        std::string error;
        if (!state::append_segment(stored, error)) {
            active_ = false;
            return;
        }

        record.text = std::move(body);
        recorded_.push_back(std::move(record));
    }

    void recorder::set_facts(std::string_view delta_json) {
        if (!opened_ || finished_) {
            return;
        }
        std::string error;
        auto        turn = state::load_turn(id_, error);
        if (!turn) {
            return;
        }
        (void) state::set_facts_delta(turn->session_id, id_, delta_json, error);

        // The agent fact names the controller that produced the last agentic
        // answer in the chain. Copy it onto the turn so a stored turn is
        // self-describing even when the session agent changes later.
        auto const delta = json::parse(delta_json, nullptr, false);
        if (!delta.is_discarded() && delta.is_object() && delta.contains("set") && delta["set"].is_object()) {
            auto const& set = delta["set"];
            if (set.contains("agent") && set["agent"].is_string()) {
                turn->agent = set["agent"].get<std::string>();
                (void) state::append_turn(*turn, error);
            }
        }
    }

    void recorder::finish(int exit_code, bool incomplete) {
        if (!opened_ || finished_) {
            return;
        }
        finished_ = true;

        auto const        now      = std::chrono::system_clock::now();
        bool              redacted = false;
        std::string const body     = join_emitted(recorded_, redacted);

        std::string error;
        auto        turn = state::load_turn(id_, error);
        if (turn) {
            turn->exit_code    = exit_code;
            turn->incomplete   = incomplete;
            turn->redacted     = redacted;
            turn->output_bytes = body.size() + (redacted && !body.empty() ? sanitize::kRedactionLegend.size() + 1 : 0);
            turn->finished     = true;
            turn->time_updated = static_cast<std::int64_t>(std::chrono::system_clock::to_time_t(now));
            (void) state::append_turn(*turn, error);
        }
        prune();
    }

    std::string format_time(std::int64_t epoch_seconds) {
        auto const value = static_cast<std::time_t>(epoch_seconds);
        std::tm    local{};
        localtime_r(&value, &local);
        std::array<char, 32> buffer{};
        std::strftime(buffer.data(), buffer.size(), "%Y-%m-%d %H:%M:%S", &local);
        return {buffer.data()};
    }

    std::string human_bytes(std::uintmax_t bytes) {
        constexpr std::array<std::string_view, 5> units{"B", "K", "M", "G", "T"};
        auto                                      value = static_cast<double>(bytes);
        std::size_t                               unit  = 0;
        while (value >= 1024.0 && unit + 1 < units.size()) {
            value /= 1024.0;
            ++unit;
        }
        if (unit == 0) {
            return std::format("{}B", bytes);
        }
        return std::format("{:.1f}{}", value, units[unit]);
    }

} // namespace dana
