#include "diagnostics.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::diagnostics {

    namespace {

        constexpr std::string_view kSeverityMarkers[] = {": warning: ", ": error: ", ": note: "};

        std::string_view rstrip_cr(std::string_view line) {
            if (!line.empty() && line.back() == '\r') {
                line.remove_suffix(1);
            }
            return line;
        }

        // The leading `path:line:col` of a diagnostic header, or nullopt when the
        // text before the severity is not a location.
        struct location {
            std::string_view path;
            std::size_t      line = 0;
            std::size_t      col  = 0;
        };

        std::optional<location> parse_location(std::string_view prefix) {
            auto const col_colon = prefix.rfind(':');
            if (col_colon == std::string_view::npos) {
                return std::nullopt;
            }
            auto const line_colon = prefix.rfind(':', col_colon == 0 ? 0 : col_colon - 1);
            if (line_colon == std::string_view::npos || line_colon == 0) {
                return std::nullopt;
            }

            auto parse_uint = [](std::string_view text) -> std::optional<std::size_t> {
                std::size_t value    = 0;
                auto const [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
                if (ec != std::errc{} || ptr != text.data() + text.size()) {
                    return std::nullopt;
                }
                return value;
            };

            auto const line = parse_uint(prefix.substr(line_colon + 1, col_colon - line_colon - 1));
            auto const col  = parse_uint(prefix.substr(col_colon + 1));
            if (!line || !col) {
                return std::nullopt;
            }
            return location{prefix.substr(0, line_colon), *line, *col};
        }

        // `path:line:col: severity: message [check]` -> the parts, when the line is
        // a diagnostic header.
        struct header {
            location    where;
            std::string severity;
            std::string message;
            std::string check;
        };

        std::optional<header> parse_header(std::string_view line) {
            std::size_t      marker_at = std::string_view::npos;
            std::string_view severity;
            for (std::string_view const marker : kSeverityMarkers) {
                auto const at = line.find(marker);
                if (at != std::string_view::npos && (marker_at == std::string_view::npos || at < marker_at)) {
                    marker_at = at;
                    severity  = marker.substr(2, marker.size() - 4); // "warning"/"error"/"note"
                }
            }
            if (marker_at == std::string_view::npos) {
                return std::nullopt;
            }
            auto const where = parse_location(line.substr(0, marker_at));
            if (!where) {
                return std::nullopt;
            }

            // Every marker is `: <severity>: `, so the message starts a fixed
            // distance past the marker regardless of which severity matched.
            std::string_view message = line.substr(marker_at + 2 + severity.size() + 2);

            header result;
            result.where = *where;
            result.severity.assign(severity);

            // A trailing ` [check]` names the check; `[check,-warnings-as-errors]`
            // keeps only the check name.
            if (message.size() >= 3 && message.ends_with(']')) {
                auto const open = message.rfind(" [");
                if (open != std::string_view::npos) {
                    auto check = message.substr(open + 2, message.size() - open - 3);
                    if (auto const comma = check.find(','); comma != std::string_view::npos) {
                        check = check.substr(0, comma);
                    }
                    result.check.assign(check);
                    message = message.substr(0, open);
                }
            }
            result.message.assign(message);
            return result;
        }

        // Whitespace-led lines are the source echo / caret continuation of the
        // preceding diagnostic.
        bool is_continuation(std::string_view line) {
            return !line.empty() && (line.front() == ' ' || line.front() == '\t');
        }

        std::vector<std::string> components(std::string_view path) {
            std::vector<std::string> out;
            std::string              current;
            for (char const ch : path) {
                if (ch == '/' || ch == '\\') {
                    if (!current.empty() && current != ".") {
                        out.push_back(std::move(current));
                    }
                    current.clear();
                } else {
                    current.push_back(ch);
                }
            }
            if (!current.empty() && current != ".") {
                out.push_back(std::move(current));
            }
            return out;
        }

        bool ends_with_components(std::vector<std::string> const& longer, std::vector<std::string> const& shorter) {
            if (shorter.size() > longer.size()) {
                return false;
            }
            return std::equal(shorter.rbegin(), shorter.rend(), longer.rbegin());
        }

        // First-seen order, but grouped by path.
        std::vector<std::string> paths_in_order(std::vector<diagnostic> const& diagnostics) {
            std::vector<std::string> paths;
            for (auto const& d : diagnostics) {
                if (std::ranges::find(paths, d.path) == paths.end()) {
                    paths.push_back(d.path);
                }
            }
            return paths;
        }

        std::string join(std::vector<std::string> const& items, std::string_view separator) {
            std::string out;
            for (std::size_t i = 0; i < items.size(); ++i) {
                if (i != 0) {
                    out += separator;
                }
                out += items[i];
            }
            return out;
        }

    } // namespace

    parsed_output parse(std::string_view output) {
        parsed_output result;
        diagnostic*   current = nullptr;

        std::size_t pos = 0;
        while (pos <= output.size()) {
            auto const       newline    = output.find('\n', pos);
            auto const       end        = newline == std::string_view::npos ? output.size() : newline;
            std::string_view line       = rstrip_cr(output.substr(pos, end - pos));
            std::string      terminator = newline == std::string_view::npos ? "" : "\n";

            if (auto const header = parse_header(line); header) {
                diagnostic d;
                d.path     = std::string(header->where.path);
                d.line     = header->where.line;
                d.col      = header->where.col;
                d.severity = header->severity;
                d.message  = header->message;
                d.check    = header->check;
                d.text     = std::string(line) + terminator;
                result.diagnostics.push_back(std::move(d));
                current = &result.diagnostics.back();
            } else if (current != nullptr && is_continuation(line)) {
                current->text += std::string(line) + terminator;
            } else if (!line.empty()) {
                // A non-indented, non-header line ends the block: it is a summary
                // such as `3 warnings generated.` or `Suppressed 4 warnings ...`.
                current = nullptr;
                result.other.emplace_back(line);
            }

            if (newline == std::string_view::npos) {
                break;
            }
            pos = newline + 1;
        }

        return result;
    }

    bool matches_targets(std::string_view path, std::vector<std::string> const& targets) {
        auto const actual = components(path);
        for (auto const& target : targets) {
            if (path == target) {
                return true;
            }
            if (ends_with_components(actual, components(target))) {
                return true;
            }
        }
        return false;
    }

    std::vector<diagnostic> filter_to_targets(std::vector<diagnostic> const&  all,
                                              std::vector<std::string> const& targets) {
        std::vector<diagnostic> kept;
        for (auto const& d : all) {
            if (matches_targets(d.path, targets)) {
                kept.push_back(d);
            }
        }
        return kept;
    }

    std::string to_text(std::vector<diagnostic> const& diagnostics) {
        std::string out;
        for (auto const& d : diagnostics) {
            out += d.text;
        }
        return out;
    }

    std::string summarize(std::vector<diagnostic> const& diagnostics) {
        std::string                    out;
        std::vector<std::string> const paths = paths_in_order(diagnostics);

        for (auto const& path : paths) {
            std::map<std::string, std::size_t> counts;
            std::size_t                        total = 0;
            for (auto const& d : diagnostics) {
                if (d.path != path || d.severity == "note") {
                    continue;
                }
                ++counts[d.check.empty() ? std::string{"<no check>"} : d.check];
                ++total;
            }
            if (total == 0) {
                continue;
            }

            std::vector<std::pair<std::string, std::size_t>> sorted(counts.begin(), counts.end());
            std::ranges::sort(sorted, [](auto const& a, auto const& b) {
                if (a.second != b.second) {
                    return a.second > b.second;
                }
                return a.first < b.first;
            });

            out += path + " (" + std::to_string(total) + (total == 1 ? " diagnostic)" : " diagnostics)") + "\n";
            for (auto const& [check, count] : sorted) {
                out += "  " + check + " x" + std::to_string(count) + "\n";
            }
        }

        return out;
    }

    std::string to_worklist(std::vector<diagnostic> const& diagnostics) {
        std::string                    out;
        std::vector<std::string> const paths = paths_in_order(diagnostics);

        for (auto const& path : paths) {
            std::vector<diagnostic const*> const items = [&] {
                std::vector<diagnostic const*> found;
                for (auto const& d : diagnostics) {
                    if (d.path == path && d.severity != "note") {
                        found.push_back(&d);
                    }
                }
                return found;
            }();

            if (items.empty()) {
                continue;
            }
            out += path + " (" + std::to_string(items.size()) + ")\n";
            for (std::size_t i = 0; i < items.size(); ++i) {
                auto const& d = *items[i];
                out += "  " + std::to_string(i + 1) + ". " + std::to_string(d.line) + ":" + std::to_string(d.col) +
                       "  " + (d.check.empty() ? d.severity : d.check) + "  " + d.message + "\n";
            }
        }

        return out;
    }

    std::string to_suppressions(std::vector<diagnostic> const& diagnostics) {
        std::string                    out;
        std::vector<std::string> const paths = paths_in_order(diagnostics);

        for (auto const& path : paths) {
            std::vector<diagnostic const*> const items = [&] {
                std::vector<diagnostic const*> found;
                for (auto const& d : diagnostics) {
                    if (d.path == path && d.severity != "note") {
                        found.push_back(&d);
                    }
                }
                return found;
            }();

            if (items.empty()) {
                continue;
            }

            std::vector<std::string> checks;
            for (auto const* d : items) {
                if (!d->check.empty() && std::ranges::find(checks, d->check) == checks.end()) {
                    checks.push_back(d->check);
                }
            }
            std::ranges::sort(checks);

            out += path + "\n";
            if (!checks.empty()) {
                out += "  file-level (line 1 .. end):\n";
                out += "    // NOLINTBEGIN(" + join(checks, ", ") + ")\n";
                out += "    // NOLINTEND(" + join(checks, ", ") + ")\n";
            }
            out += "  per-line:\n";

            std::vector<std::pair<std::size_t, std::string>> lines;
            for (auto const* d : items) {
                auto const entry = std::pair{d->line, d->check.empty() ? d->severity : d->check};
                if (std::ranges::find(lines, entry) == lines.end()) {
                    lines.push_back(entry);
                }
            }
            std::ranges::sort(lines);
            for (auto const& [line, check] : lines) {
                out += "    " + std::to_string(line) + ": // NOLINT(" + check + ")\n";
            }
            out += "\n";
        }

        return out;
    }

    change_set diff(std::vector<diagnostic> const& before, std::vector<diagnostic> const& after) {
        // Identity omits line/column on purpose: an edit above a diagnostic shifts
        // it, and that should not read as "one fixed, one new".
        auto const identity = [](diagnostic const& d) {
            std::string key  = d.path;
            key             += '\x1f';
            key             += d.check;
            key             += '\x1f';
            key             += d.message;
            return key;
        };

        std::map<std::string, std::size_t> before_count;
        std::map<std::string, std::size_t> after_count;
        for (auto const& d : before) {
            if (d.severity != "note") {
                ++before_count[identity(d)];
            }
        }
        for (auto const& d : after) {
            if (d.severity != "note") {
                ++after_count[identity(d)];
            }
        }

        // An identity present `after_count` times where it was `before_count` times
        // has `max(0, after - before)` extra occurrences: the first `before` are the
        // ones that were already known, the rest are new (and symmetric for removed).
        change_set                         result;
        std::map<std::string, std::size_t> removed_seen;
        for (auto const& d : before) {
            if (d.severity == "note") {
                continue;
            }
            auto const id      = identity(d);
            auto const surplus = before_count[id] > after_count[id] ? before_count[id] - after_count[id] : 0;
            if (removed_seen[id]++ < surplus) {
                result.removed.push_back(d);
            }
        }
        std::map<std::string, std::size_t> added_seen;
        for (auto const& d : after) {
            if (d.severity == "note") {
                continue;
            }
            auto const id      = identity(d);
            auto const surplus = after_count[id] > before_count[id] ? after_count[id] - before_count[id] : 0;
            if (added_seen[id]++ < surplus) {
                result.added.push_back(d);
            }
        }
        return result;
    }

    std::string format_change(change_set const& change) {
        if (change.removed.empty() && change.added.empty()) {
            return "No new or resolved diagnostics.\n";
        }
        std::string out =
          std::to_string(change.removed.size()) + " fixed, " + std::to_string(change.added.size()) + " new.\n";
        if (!change.removed.empty()) {
            out += "Fixed:\n";
            for (auto const& d : change.removed) {
                out += "  " + d.path + ":" + std::to_string(d.line) + ":" + std::to_string(d.col) + "  " +
                       (d.check.empty() ? d.severity : d.check) + "\n";
            }
        }
        if (!change.added.empty()) {
            out += "New:\n";
            out += to_text(change.added);
            if (!out.ends_with('\n')) {
                out += '\n';
            }
        }
        return out;
    }

} // namespace dana::diagnostics
