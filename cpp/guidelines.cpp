#include "guidelines.hpp"

#include "io.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <format>
#include <fstream>
#include <iomanip>
#include <optional>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dana::cpp_core {

    namespace {

        constexpr std::string_view kMagic = "DANA-CGIDX-1";

        // Reject malformed UTF-8 so a corrupt download cannot be silently
        // indexed. Overlong encodings, surrogates and code points above
        // U+10FFFF are invalid, as are truncated sequences.
        [[nodiscard]] bool valid_utf8(std::string_view text) {
            std::size_t i = 0;
            while (i < text.size()) {
                auto const lead = static_cast<unsigned char>(text[i]);
                if (lead < 0x80) {
                    ++i;
                    continue;
                }

                std::size_t   length = 0;
                std::uint32_t point  = 0;
                if ((lead & 0xE0) == 0xC0) {
                    length = 2;
                    point  = lead & 0x1FU;
                } else if ((lead & 0xF0) == 0xE0) {
                    length = 3;
                    point  = lead & 0x0FU;
                } else if ((lead & 0xF8) == 0xF0) {
                    length = 4;
                    point  = lead & 0x07U;
                } else {
                    return false;
                }

                if (i + length > text.size()) {
                    return false;
                }
                for (std::size_t k = 1; k < length; ++k) {
                    auto const next = static_cast<unsigned char>(text[i + k]);
                    if ((next & 0xC0) != 0x80) {
                        return false;
                    }
                    point = (point << 6U) | (next & 0x3FU);
                }

                if ((length == 2 && point < 0x80) || (length == 3 && point < 0x800) ||
                    (length == 4 && point < 0x1'0000) || point > 0x10'FFFF || (point >= 0xD800 && point <= 0xDFFF))
                {
                    return false;
                }
                i += length;
            }
            return true;
        }

        [[nodiscard]] std::uint64_t fingerprint(std::string_view text) {
            std::uint64_t hash = 14'695'981'039'346'656'037ULL;
            for (char const c : text) {
                hash ^= static_cast<unsigned char>(c);
                hash *= 1'099'511'628'211ULL;
            }
            return hash;
        }

        [[nodiscard]] std::string lower_ascii(std::string_view text) {
            std::string out(text);
            for (char& c : out) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return out;
        }

        [[nodiscard]] std::string_view trim(std::string_view text) {
            auto const first = text.find_first_not_of(" \t\r");
            if (first == std::string_view::npos) {
                return {};
            }
            auto const last = text.find_last_not_of(" \t\r");
            return text.substr(first, last - first + 1);
        }

        [[nodiscard]] std::size_t run(std::string_view text, char c) {
            auto const first = text.find_first_not_of(c);
            return first == std::string_view::npos ? text.size() : first;
        }

        struct [[nodiscard]] fence {
            std::size_t width  = 0;
            char        marker = '\0';

            bool consumes(std::string_view line) {
                if (width != 0) {
                    auto const n = run(line, marker);
                    if (n >= width && trim(line.substr(n)).empty()) {
                        width = 0;
                    }
                    return true;
                }
                if (line.empty() || (line.front() != '`' && line.front() != '~')) {
                    return false;
                }
                auto const n = run(line, line.front());
                if (n < 3 || (line.front() == '`' && line.find('`', n) != std::string_view::npos)) {
                    return false;
                }
                width  = n;
                marker = line.front();
                return true;
            }
        };

        [[nodiscard]] std::optional<section> heading(std::string_view line) {
            auto const n = run(line, '#');
            if (n == 0 || n > 6 || (line.size() > n && line[n] != ' ' && line[n] != '\t')) {
                return std::nullopt;
            }

            std::string_view title = trim(line.substr(n));
            auto const       last  = title.find_last_not_of('#');
            if (last == std::string_view::npos) {
                title = {};
            } else if (title[last] == ' ' || title[last] == '\t') {
                title = trim(title.substr(0, last));
            }

            section row;
            row.depth = n;
            row.title = std::string(title);

            static std::regex const tag(R"re(^<a\s+(?:name|id)\s*=\s*(["'])([^"']+)\1\s*>\s*</a>\s*)re",
                                        std::regex::icase);
            static std::regex const rule(R"(^([A-Za-z][A-Za-z0-9-]*(?:\.[A-Za-z][A-Za-z0-9-]*)*\.[0-9]+\??):)");

            std::smatch match;
            if (std::regex_search(row.title, match, tag)) {
                row.anchor = match[2];
                row.title.erase(0, static_cast<std::size_t>(match.length()));
            }
            if (std::regex_search(row.title, match, rule)) {
                row.key = match[1];
            }
            return row;
        }

        [[nodiscard]] std::string title_body(section const& row) {
            std::string_view title = row.title;
            if (!row.key.empty() && title.starts_with(row.key)) {
                title.remove_prefix(row.key.size());
                if (!title.empty() && title.front() == ':') {
                    title.remove_prefix(1);
                }
                title = trim(title);
            }
            return std::string(title);
        }

        [[nodiscard]] std::string short_title(std::string_view title) {
            while (!title.empty() && title.back() == ')') {
                auto const open = title.rfind('(');
                if (open == std::string_view::npos) {
                    break;
                }
                title = trim(title.substr(0, open));
            }
            return std::string(title);
        }

        void add_alias(section& row, std::string alias) {
            if (alias.empty() || alias == row.slug) {
                return;
            }
            if (std::ranges::find(row.aliases, alias) == row.aliases.end()) {
                row.aliases.push_back(std::move(alias));
            }
        }

        void compute_aliases(section& row) {
            auto const body = title_body(row);
            if (!row.key.empty()) {
                add_alias(row, slugify(row.key));
            }
            if (!row.anchor.empty()) {
                add_alias(row, lower_ascii(row.anchor));
            }
            if (!body.empty()) {
                add_alias(row, slugify(body));
                add_alias(row, slugify(short_title(body)));
            }
        }

        [[nodiscard]] std::optional<index> load_cache(std::filesystem::path const& path, stamp const& expected) {
            std::ifstream in(path, std::ios::binary);
            if (!in) {
                return std::nullopt;
            }

            std::string   version;
            stamp         saved{};
            index         idx;
            std::uint64_t checksum = 0;
            std::uint64_t count    = 0;
            if (!(in >> version >> saved.bytes >> saved.ticks >> idx.digest >> checksum >> count) ||
                version != kMagic || !(saved == expected) || count == 0 || count > expected.bytes || in.get() != '\n')
            {
                return std::nullopt;
            }

            std::ostringstream buffer;
            buffer << in.rdbuf();
            auto data = std::move(buffer).str();
            if (fingerprint(data) != checksum) {
                return std::nullopt;
            }

            std::istringstream rows(std::move(data));
            for (std::uint64_t i = 0; i < count; ++i) {
                section row;
                if (!(rows >> row.depth >> row.parent >> row.first_line >> row.last_line >> row.begin >> row.body >>
                      row.direct_end >> row.end >> std::quoted(row.slug) >> std::quoted(row.key) >>
                      std::quoted(row.anchor) >> std::quoted(row.title)) ||
                    row.depth == 0 || row.depth > 6 || row.parent > i || row.first_line == 0 ||
                    row.first_line > row.last_line || row.begin > row.body || row.body > row.direct_end ||
                    row.direct_end > row.end || row.end > expected.bytes)
                {
                    return std::nullopt;
                }
                idx.rows.push_back(std::move(row));
            }
            rows >> std::ws;
            if (!rows.eof()) {
                return std::nullopt;
            }
            for (auto& row : idx.rows) {
                compute_aliases(row);
            }
            return idx;
        }

        [[nodiscard]] bool save_cache(std::filesystem::path const& path, stamp const& st, index const& idx) {
            std::ostringstream rows;
            for (auto const& row : idx.rows) {
                rows << row.depth << ' ' << row.parent << ' ' << row.first_line << ' ' << row.last_line << ' '
                     << row.begin << ' ' << row.body << ' ' << row.direct_end << ' ' << row.end << ' '
                     << std::quoted(row.slug) << ' ' << std::quoted(row.key) << ' ' << std::quoted(row.anchor) << ' '
                     << std::quoted(row.title) << '\n';
            }
            auto const      data = std::move(rows).str();
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
            if (ec) {
                return false;
            }

            auto const temp = unique_temp_path(path);
            {
                std::ofstream out(temp, std::ios::binary | std::ios::trunc);
                if (!out) {
                    return false;
                }
                out << kMagic << ' ' << st.bytes << ' ' << st.ticks << ' ' << idx.digest << ' ' << fingerprint(data)
                    << ' ' << idx.rows.size() << '\n'
                    << data;
                if (!out) {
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

        [[nodiscard]] bool contains_any_alias(section const& row, std::string_view value) {
            return std::ranges::any_of(row.aliases, [&](std::string const& alias) {
                return alias == value;
            });
        }

        [[nodiscard]] bool starts_with_any_alias(section const& row, std::string_view value) {
            return std::ranges::any_of(row.aliases, [&](std::string const& alias) {
                return alias.starts_with(value);
            });
        }

        [[nodiscard]] std::size_t count_occurrences(std::string_view haystack, std::string_view needle) {
            if (needle.empty()) {
                return 0;
            }
            std::size_t count = 0;
            std::size_t pos   = 0;
            while ((pos = haystack.find(needle, pos)) != std::string_view::npos) {
                ++count;
                pos += needle.size();
            }
            return count;
        }

    } // namespace

    stamp file_stamp(std::filesystem::path const& path) {
        std::error_code ec;
        auto const      bytes = std::filesystem::file_size(path, ec);
        if (ec) {
            return {};
        }
        auto const ticks = std::filesystem::last_write_time(path, ec);
        if (ec) {
            return {};
        }
        return stamp{.bytes = bytes, .ticks = static_cast<std::int64_t>(ticks.time_since_epoch().count())};
    }

    std::string slugify(std::string_view text) {
        std::string out;
        bool        gap = false;
        for (char const raw : text) {
            auto c = static_cast<unsigned char>(raw);
            if (c >= 'A' && c <= 'Z') {
                c = static_cast<unsigned char>(c - 'A' + 'a');
            }
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
                if (gap && !out.empty()) {
                    out.push_back('-');
                }
                out.push_back(static_cast<char>(c));
                gap = false;
            } else {
                gap = true;
            }
        }
        return out.empty() ? std::string{"section"} : out;
    }

    index parse(std::string_view document) {
        if (document.contains('\0')) {
            throw std::runtime_error("expected UTF-8 Markdown, found NUL");
        }
        if (!valid_utf8(document)) {
            throw std::runtime_error("expected UTF-8 Markdown, found an invalid byte sequence");
        }

        index idx;
        idx.digest                                        = fingerprint(document);
        auto&                                        rows = idx.rows;
        std::vector<std::size_t>                     stack;
        std::unordered_set<std::string>              used;
        std::unordered_map<std::string, std::size_t> suffix;
        fence                                        current_fence;
        bool                                         comment = false;
        std::size_t                                  line    = 0;

        auto const close = [&](std::size_t pos) {
            auto& row     = rows[stack.back()];
            row.end       = pos;
            row.last_line = line;
            stack.pop_back();
        };

        for (std::size_t pos = 0; pos < document.size();) {
            auto const nl   = document.find('\n', pos);
            auto const next = nl == std::string_view::npos ? document.size() : nl + 1;
            auto       raw  = document.substr(pos, (nl == std::string_view::npos ? next : nl) - pos);
            if (pos == 0 && raw.starts_with("\xEF\xBB\xBF")) {
                raw.remove_prefix(3);
            }

            auto const indent = raw.find_first_not_of(' ');
            auto const text   = indent <= 3 ? raw.substr(indent) : std::string_view{};

            if (comment) {
                comment = !raw.contains("-->");
            } else if (!current_fence.consumes(text)) {
                if (text.starts_with("<!--")) {
                    comment = text.find("-->", 4) == std::string_view::npos;
                } else if (auto row = heading(text)) {
                    while (!stack.empty() && rows[stack.back()].depth >= row->depth) {
                        close(pos);
                    }
                    row->parent     = stack.empty() ? 0 : stack.back() + 1;
                    row->first_line = line + 1;
                    row->begin      = pos;
                    row->body       = next;

                    std::string base = slugify(row->key.empty() ? row->title : row->key);
                    if (row->parent != 0 && row->key.empty()) {
                        auto const parent_slug = rows[row->parent - 1].slug;
                        base.insert(0, "/");
                        base.insert(0, parent_slug);
                    }
                    row->slug = base;
                    while (!used.insert(row->slug).second) {
                        row->slug = base + "-" + std::to_string(++suffix[base] + 1);
                    }

                    if (!rows.empty()) {
                        rows.back().direct_end = pos;
                    }
                    stack.push_back(rows.size());
                    rows.push_back(std::move(*row));
                }
            }

            ++line;
            pos = next;
        }

        if (rows.empty()) {
            throw std::runtime_error("no ATX headings found");
        }
        rows.back().direct_end = document.size();
        while (!stack.empty()) {
            close(document.size());
        }

        for (auto& row : rows) {
            compute_aliases(row);
        }
        return idx;
    }

    index load_or_build(
      std::filesystem::path const& source_path,
      std::string_view             document,
      std::filesystem::path const& cache_path,
      bool                         rebuild,
      bool                         verify) {
        auto const st = file_stamp(source_path);
        if (!rebuild) {
            if (auto cached = load_cache(cache_path, st)) {
                if (!verify || cached->digest == fingerprint(document)) {
                    return std::move(*cached);
                }
            }
        }

        auto idx = parse(document);
        (void) save_cache(cache_path, st, idx);
        return idx;
    }

    std::vector<section const*> resolve(index const& idx, std::string_view query) {
        auto const trimmed = trim(query);
        if (trimmed.empty()) {
            return {};
        }

        auto const q   = slugify(trimmed);
        auto const raw = lower_ascii(trimmed);

        std::vector<section const*>        result;
        std::unordered_set<section const*> seen;
        auto const                         add = [&](section const& row) {
            if (seen.insert(&row).second) {
                result.push_back(&row);
            }
        };

        for (auto const& row : idx.rows) {
            if (row.slug == q || contains_any_alias(row, q) || lower_ascii(row.key) == raw ||
                (!row.key.empty() && slugify(row.key) == q) || lower_ascii(row.anchor) == raw)
            {
                add(row);
            }
        }
        if (!result.empty()) {
            return result;
        }

        for (auto const& row : idx.rows) {
            if (row.slug.starts_with(q) || starts_with_any_alias(row, q) ||
                (!row.title.empty() && slugify(row.title).starts_with(q)) ||
                (!row.title.empty() && lower_ascii(row.title).starts_with(raw)))
            {
                add(row);
            }
        }
        if (!result.empty()) {
            return result;
        }

        for (auto const& row : idx.rows) {
            if (row.slug.contains(q) || lower_ascii(row.title).contains(raw)) {
                add(row);
            }
        }
        return result;
    }

    std::vector<section const*>
    search(index const& idx, std::string_view document, std::span<std::string_view const> terms, std::size_t limit) {
        std::vector<std::string> lowered;
        lowered.reserve(terms.size());
        for (auto const term : terms) {
            auto value = lower_ascii(trim(term));
            if (!value.empty()) {
                lowered.push_back(std::move(value));
            }
        }
        if (lowered.empty() || limit == 0) {
            return {};
        }

        struct scored {
            section const* row   = nullptr;
            std::size_t    score = 0;
            std::size_t    order = 0;
        };

        std::vector<scored> scored_rows;

        for (std::size_t i = 0; i < idx.rows.size(); ++i) {
            auto const& row   = idx.rows[i];
            auto const  title = lower_ascii(row.title);
            auto const  body  = lower_ascii(document.substr(row.body, row.direct_end - row.body));

            std::size_t score = 0;
            bool        all   = true;
            for (auto const& term : lowered) {
                auto const title_hits = count_occurrences(title, term);
                auto const body_hits  = count_occurrences(body, term);
                if (title_hits == 0 && body_hits == 0) {
                    all = false;
                    break;
                }
                score += title_hits * 1000U + body_hits;
            }
            if (all) {
                scored_rows.push_back({.row = &row, .score = score, .order = i});
            }
        }

        std::ranges::sort(scored_rows, [](scored const& a, scored const& b) {
            if (a.score != b.score) {
                return a.score > b.score;
            }
            return a.order < b.order;
        });

        std::vector<section const*> result;
        auto const                  count = std::min(limit, scored_rows.size());
        result.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            result.push_back(scored_rows[i].row);
        }
        return result;
    }

    std::string render_section(std::string_view document, section const& row, bool body_only) {
        auto const begin = body_only ? row.body : row.begin;
        auto const end   = body_only ? row.direct_end : row.end;
        if (begin > end || end > document.size()) {
            return {};
        }
        return std::string(document.substr(begin, end - begin));
    }

} // namespace dana::cpp_core
