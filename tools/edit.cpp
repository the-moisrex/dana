#include "../core/fs.hpp"
#include "../core/process.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/catalog_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/schema.hpp"
#include "../runtime/signals.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_descriptor.hpp"
#include "../runtime/tool_hooks.hpp"
#include "../syntax/symbols.hpp"
#include "../toolkit/code_intel.hpp"
#include "core/strings.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef _WIN32
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    include <windows.h>
#endif

namespace dana {

    namespace {

        constexpr std::string_view crlf    = "\r\n";
        constexpr std::string_view lf_only = "\n";

        struct byte_match {
            std::size_t start{};
            std::size_t end{};
        };

        // --line/--end take a 1-based line number. Reject zero, a negative sign and
        // trailing junk, so a model gets a clear error instead of an off-by-one.
        // todo: move this function into `core/numbers` files, optimize it and make it general, and see if we need to use it in other places as well or not.
        [[nodiscard]] std::size_t parse_line_number(std::string_view text, std::string_view flag) {
            std::size_t value    = 0;
            auto const [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (ec != std::errc{} || ptr != text.data() + text.size() || value == 0) [[unlikely]] {
                throw usage_error{std::string(flag) + " needs a positive line number.\n"};
            }
            return value;
        }

        // todo: move utf-8 helper functions into their own `core/unicode` files.
        // ---- UTF-8 helpers ---------------------------------------------------------

        // Offsets has one entry per decoded code point plus a final sentinel. Invalid
        // input bytes use out-of-Unicode sentinels, so they cannot match valid code
        // points; offsets still map each element to the original byte sequence.
        struct cp_text {
            std::vector<char32_t>    cps;
            std::vector<std::size_t> offsets;
        };

        [[nodiscard]] constexpr bool is_utf8_continuation(std::uint8_t c) noexcept {
            return (c & 0xC0U) == 0x80U;
        }

        [[nodiscard]] cp_text decode_utf8(std::string_view s) {
            cp_text out;
            out.cps.reserve(s.size());
            out.offsets.reserve(s.size() + 1);

            for (std::size_t i = 0; i < s.size();) {
                out.offsets.push_back(i);

                auto const  lead = static_cast<std::uint8_t>(s[i]);
                char32_t    cp{};
                std::size_t length{};

                if (lead < 0x80U) {
                    cp     = lead;
                    length = 1;
                } else if ((lead & 0xE0U) == 0xC0U) {
                    cp     = lead & 0x1FU;
                    length = 2;
                } else if ((lead & 0xF0U) == 0xE0U) {
                    cp     = lead & 0x0FU;
                    length = 3;
                } else if ((lead & 0xF8U) == 0xF0U) {
                    cp     = lead & 0x07U;
                    length = 4;
                }

                if (length == 0 || length > s.size() - i) [[unlikely]] {
                    out.cps.push_back(0x11'0000U + lead);
                    ++i;
                    continue;
                }

                bool valid = true;
                for (std::size_t k = 1; k < length; ++k) {
                    auto const continuation = static_cast<std::uint8_t>(s[i + k]);
                    if (!is_utf8_continuation(continuation)) [[unlikely]] {
                        valid = false;
                        break;
                    }
                    cp = (cp << 6) | (continuation & 0x3FU);
                }

                if (valid) {
                    // Reject overlong encodings, UTF-16 surrogates, and values outside
                    // the Unicode scalar range. Consume only the lead byte on failure,
                    // matching the forgiving byte-by-byte fallback behavior.
                    valid = (length != 2 || cp >= 0x80U) && (length != 3 || cp >= 0x800U) &&
                            (length != 4 || cp >= 0x1'0000U) && (cp < 0xD800U || cp > 0xDFFFU) && cp <= 0x10'FFFFU;
                }

                if (!valid) [[unlikely]] {
                    out.cps.push_back(0x11'0000U + lead);
                    ++i;
                    continue;
                }

                out.cps.push_back(cp);
                i += length;
            }

            out.offsets.push_back(s.size());
            return out;
        }

        [[nodiscard]] constexpr char32_t normalize_cp(char32_t cp) noexcept {
            switch (cp) {
                case U'\u2018':
                case U'\u2019':
                case U'\u201A':
                case U'\u201B': return U'\'';
                case U'\u201C':
                case U'\u201D':
                case U'\u201E':
                case U'\u201F': return U'"';
                case U'\u2010':
                case U'\u2011':
                case U'\u2012':
                case U'\u2013':
                case U'\u2014':
                case U'\u2015':
                case U'\u2212': return U'-';
                case U'\u00A0': return U' ';
                default: break;
            }

            if (cp >= 0x2002U && cp <= 0x200AU) {
                return U' ';
            }
            if (cp == 0x202FU || cp == 0x205FU || cp == 0x3000) {
                return U' ';
            }
            return cp;
        }

        void encode_utf8(std::string& out, char32_t cp) {
            if (cp >= 0x11'0000U) {
                out += static_cast<char>(cp - 0x11'0000U);
            } else if (cp < 0x80U) {
                out += static_cast<char>(cp);
            } else if (cp < 0x800U) {
                out += static_cast<char>(0xC0U | (cp >> 6));
                out += static_cast<char>(0x80U | (cp & 0x3FU));
            } else if (cp < 0x1'0000U) {
                out += static_cast<char>(0xE0U | (cp >> 12));
                out += static_cast<char>(0x80U | ((cp >> 6) & 0x3FU));
                out += static_cast<char>(0x80U | (cp & 0x3FU));
            } else {
                out += static_cast<char>(0xF0U | (cp >> 18));
                out += static_cast<char>(0x80U | ((cp >> 12) & 0x3FU));
                out += static_cast<char>(0x80U | ((cp >> 6) & 0x3FU));
                out += static_cast<char>(0x80U | (cp & 0x3FU));
            }
        }

        [[nodiscard]] std::string normalize_for_match(std::string_view s) {
            auto const decoded = decode_utf8(s);

            std::string out;
            out.reserve(s.size());
            for (auto const cp : decoded.cps) {
                encode_utf8(out, normalize_cp(cp));
            }
            return out;
        }

        // ---- LF view / byte position bookkeeping ----------------------------------

        // Collapses CRLF to LF and records the LF-view byte position at which each CR
        // was removed. The vector is naturally sorted by construction.
        struct lf_view {
            std::string              text;
            std::vector<std::size_t> removed;
        };

        [[nodiscard]] lf_view make_lf_view(std::string_view source) {
            lf_view view;
            view.text.reserve(source.size());

            std::size_t collapse_count{};
            for (std::size_t i = 0; i < source.size(); ++i) {
                if (i + 1 < source.size() && source[i] == '\r' && source[i + 1] == '\n') {
                    view.removed.push_back(i - collapse_count);
                    ++collapse_count;
                    view.text += '\n';
                    ++i;
                } else {
                    view.text += source[i];
                }
            }

            return view;
        }

        [[nodiscard]] std::string normalize_newlines(std::string_view s) {
            std::string out;
            out.reserve(s.size());

            for (std::size_t i = 0; i < s.size(); ++i) {
                if (i + 1 < s.size() && s[i] == '\r' && s[i + 1] == '\n') {
                    out += '\n';
                    ++i;
                } else {
                    out += s[i];
                }
            }

            return out;
        }

        [[nodiscard]] std::size_t count_before(std::span<std::size_t const> sorted, std::size_t pos) {
            return static_cast<std::size_t>(std::lower_bound(sorted.begin(), sorted.end(), pos) - sorted.begin());
        }

        [[nodiscard]] std::size_t count_substr(std::string_view s, std::string_view sub) {
            std::size_t count{};
            std::size_t pos{};

            while ((pos = s.find(sub, pos)) != std::string_view::npos) {
                ++count;
                pos += sub.size();
            }

            return count;
        }

        [[nodiscard]] std::string_view line_ending(std::string_view text, std::string_view fallback) {
            auto const crlf_count = count_substr(text, crlf);
            auto const total_lf   = count_substr(text, "\n");
            auto const lf_count   = total_lf - crlf_count;

            if (crlf_count == lf_count) {
                return fallback;
            }
            return crlf_count > lf_count ? crlf : lf_only;
        }

        using dana::text::rstrip_view;

        // ---- Exact and typographic tier -------------------------------------------

        [[nodiscard]] std::vector<byte_match> find_occurrences(std::string_view content, std::string_view search) {
            std::vector<byte_match> matches;

            if (search.empty() || search.size() > content.size()) [[unlikely]] {
                return matches;
            }

            for (std::size_t pos = 0; (pos = content.find(search, pos)) != std::string_view::npos;) {
                matches.push_back({.start = pos, .end = pos + search.size()});
                // Deliberately preserve the original non-overlapping exact-match
                // semantics.
                pos += search.size();
            }

            return matches;
        }

        [[nodiscard]] std::vector<byte_match> find_typographic(std::string_view lf_text, std::string_view search) {
            auto const decoded_text   = decode_utf8(lf_text);
            auto const decoded_search = decode_utf8(search);

            if (decoded_search.cps.empty() || decoded_search.cps.size() > decoded_text.cps.size()) [[unlikely]] {
                return {};
            }

            std::vector<char32_t> normalized_text;
            normalized_text.reserve(decoded_text.cps.size());
            for (auto const cp : decoded_text.cps) {
                normalized_text.push_back(normalize_cp(cp));
            }

            std::vector<char32_t> normalized_search;
            normalized_search.reserve(decoded_search.cps.size());
            for (auto const cp : decoded_search.cps) {
                normalized_search.push_back(normalize_cp(cp));
            }

            std::vector<byte_match> matches;
            for (std::size_t i = 0; i + normalized_search.size() <= normalized_text.size(); ++i) {
                bool equal = true;

                for (std::size_t k = 0; k < normalized_search.size(); ++k) {
                    if (normalized_text[i + k] != normalized_search[k]) {
                        equal = false;
                        break;
                    }
                }

                if (equal) {
                    matches.push_back(
                      {.start = decoded_text.offsets[i], .end = decoded_text.offsets[i + normalized_search.size()]});
                    i += normalized_search.size() - 1; // Keep matches non-overlapping.
                }
            }

            return matches;
        }

        // ---- Trailing-whitespace tier ---------------------------------------------

        struct line_span {
            std::size_t      start{};
            std::size_t      end{};         // Includes the line ending, if present.
            std::size_t      content_end{}; // Excludes CRLF or LF.
            std::string_view text;          // Views the original content.
            bool             has_newline{};
        };

        [[nodiscard]] std::vector<line_span> split_lines(std::string_view content) {
            std::vector<line_span> lines;
            if (content.empty()) [[unlikely]] {
                return lines;
            }

            auto const newline_count = static_cast<std::size_t>(std::count(content.begin(), content.end(), '\n'));
            lines.reserve(newline_count + 1);

            for (std::size_t pos = 0; pos < content.size();) {
                auto const eol = content.find('\n', pos);

                if (eol == std::string_view::npos) {
                    lines.push_back({
                      .start       = pos,
                      .end         = content.size(),
                      .content_end = content.size(),
                      .text        = content.substr(pos),
                      .has_newline = false,
                    });
                    break;
                }

                auto const raw_line = content.substr(pos, eol - pos);
                bool const has_cr   = !raw_line.empty() && raw_line.back() == '\r';

                lines.push_back({
                  .start       = pos,
                  .end         = eol + 1,
                  .content_end = eol - static_cast<std::size_t>(has_cr),
                  .text        = has_cr ? raw_line.substr(0, raw_line.size() - 1) : raw_line,
                  .has_newline = true,
                });

                pos = eol + 1;
            }

            return lines;
        }

        [[nodiscard]] std::vector<std::string_view> split_search(std::string_view search, bool& trailing_newline) {
            std::vector<std::string_view> lines;
            std::size_t                   pos{};

            while (true) {
                auto const eol = search.find('\n', pos);
                if (eol == std::string_view::npos) {
                    lines.emplace_back(search.substr(pos));
                    break;
                }

                lines.emplace_back(search.substr(pos, eol - pos));
                pos = eol + 1;
            }

            trailing_newline = !search.empty() && search.back() == '\n';
            if (trailing_newline && !lines.empty()) {
                lines.pop_back();
            }

            return lines;
        }

        [[nodiscard]] std::string normalized_line_key(std::string_view line) {
            auto const normalized = normalize_for_match(line);
            return std::string{rstrip_view(normalized)};
        }

        [[nodiscard]] std::vector<byte_match> find_line_occurrences(std::string_view content, std::string_view search) {
            bool       trailing_newline{};
            auto const expected = split_search(search, trailing_newline);
            auto const lines    = split_lines(content);

            if (expected.empty() || expected.size() > lines.size()) [[unlikely]] {
                return {};
            }

            // Normalize each line once. The previous nested comparison repeatedly
            // allocated and normalized the same source lines.
            std::vector<std::string> expected_keys;
            expected_keys.reserve(expected.size());
            for (auto const line : expected) {
                expected_keys.push_back(normalized_line_key(line));
            }

            std::vector<std::string> line_keys;
            line_keys.reserve(lines.size());
            for (auto const& line : lines) {
                line_keys.push_back(normalized_line_key(line.text));
            }

            std::vector<byte_match> matches;
            for (std::size_t i = 0; i + expected.size() <= lines.size(); ++i) {
                bool equal = true;

                for (std::size_t k = 0; k < expected.size(); ++k) {
                    if (line_keys[i + k] != expected_keys[k]) {
                        equal = false;
                        break;
                    }
                }

                if (!equal) {
                    continue;
                }

                auto const& last = lines[i + expected.size() - 1];
                if (trailing_newline && !last.has_newline) {
                    continue;
                }

                auto const       end = trailing_newline ? last.end : last.content_end;
                byte_match const candidate{.start = lines[i].start, .end = end};

                // Candidates are generated in ascending start/end order. Only the
                // immediately preceding accepted interval can overlap this candidate.
                if (matches.empty() || matches.back().end <= candidate.start) {
                    matches.push_back(candidate);
                }
            }

            return matches;
        }

        // The 1-based line number containing byte offset `offset`.
        [[nodiscard]] std::size_t line_of_offset(std::span<line_span const> lines, std::size_t offset) {
            std::size_t result = 1;
            for (std::size_t i = 0; i < lines.size(); ++i) {
                if (lines[i].start > offset) {
                    break;
                }
                result = i + 1;
            }
            return result;
        }

        // 1-based line numbers whose content starts with `prefix`. Used to relocate
        // a line-mode edit whose snapshot is stale after an earlier edit shifted the
        // lines.
        [[nodiscard]] std::vector<std::size_t> prefix_line_matches(std::span<line_span const> lines,
                                                                   std::string_view           prefix) {
            std::vector<std::size_t> matches;
            if (prefix.empty()) {
                return matches;
            }
            for (std::size_t i = 0; i < lines.size(); ++i) {
                if (lines[i].text.starts_with(prefix)) {
                    matches.push_back(i + 1);
                }
            }
            return matches;
        }

        // ---- Line-ending-preserving replacement ----------------------------------

        [[nodiscard]] std::vector<std::optional<std::size_t>> align_lines(
          text::string_views before,
          text::string_views after) {
            using cell_type = std::uint32_t;

            if (before.size() >= std::numeric_limits<cell_type>::max() ||
                after.size() >= std::numeric_limits<cell_type>::max()) [[unlikely]]
            {
                throw soft_error{"Replacement region has too many lines to align.\n"};
            }

            auto const rows  = before.size() + 1;
            auto const width = after.size() + 1;

            std::vector<cell_type> table;
            if (width != 0 && rows > table.max_size() / width) [[unlikely]] {
                throw soft_error{"Replacement region is too large to align.\n"};
            }
            table.assign(rows * width, cell_type{});

            for (std::size_t i = before.size(); i-- > 0;) {
                for (std::size_t j = after.size(); j-- > 0;) {
                    auto& cell = table[(i * width) + j];
                    if (before[i] == after[j]) {
                        cell = static_cast<cell_type>(table[((i + 1) * width) + (j + 1)] + 1U);
                    } else {
                        cell = std::max(table[((i + 1) * width) + j], table[(i * width) + (j + 1)]);
                    }
                }
            }

            std::vector<std::optional<std::size_t>> result(after.size());
            std::vector<std::size_t>                gap_before;
            std::vector<std::size_t>                gap_after;

            auto const flush = [&] {
                auto const count = std::min(gap_before.size(), gap_after.size());
                for (std::size_t k = 0; k < count; ++k) {
                    result[gap_after[k]] = gap_before[k];
                }
                gap_before.clear();
                gap_after.clear();
            };

            std::size_t i{};
            std::size_t j{};
            while (i < before.size() && j < after.size()) {
                if (before[i] == after[j]) {
                    flush();
                    result[j++] = i++;
                } else if (table[((i + 1) * width) + j] >= table[(i * width) + (j + 1)]) {
                    // Keep the original tie-break: prefer consuming a before-line.
                    gap_before.push_back(i++);
                } else {
                    gap_after.push_back(j++);
                }
            }

            while (i < before.size()) {
                gap_before.push_back(i++);
            }
            while (j < after.size()) {
                gap_after.push_back(j++);
            }
            flush();

            return result;
        }

        [[nodiscard]] std::string
        with_region_endings(std::string_view region, std::string_view replacement, std::string_view fallback) {
            std::vector<std::string_view> before;
            std::vector<std::string_view> endings;

            for (std::size_t pos = 0;;) {
                auto const eol = region.find('\n', pos);
                if (eol == std::string_view::npos) {
                    before.emplace_back(region.substr(pos));
                    break;
                }

                auto end_pos = eol;
                auto ending  = region.substr(eol, 1);
                if (eol > pos && region[eol - 1] == '\r') {
                    end_pos = eol - 1;
                    ending  = region.substr(eol - 1, 2);
                }

                before.emplace_back(region.substr(pos, end_pos - pos));
                endings.emplace_back(ending);
                pos = eol + 1;

                if (pos == region.size()) {
                    before.emplace_back();
                    break;
                }
            }

            std::vector<std::string_view> after;
            for (std::size_t pos = 0;;) {
                auto const eol = replacement.find('\n', pos);
                if (eol == std::string_view::npos) {
                    after.emplace_back(replacement.substr(pos));
                    break;
                }

                after.emplace_back(replacement.substr(pos, eol - pos));
                pos = eol + 1;
            }

            std::vector<std::string> before_keys;
            before_keys.reserve(before.size());
            for (auto const line : before) {
                before_keys.push_back(normalized_line_key(line));
            }

            std::vector<std::string> after_keys;
            after_keys.reserve(after.size());
            for (auto const line : after) {
                after_keys.push_back(normalized_line_key(line));
            }

            auto const aligned = align_lines(before_keys, after_keys);

            std::string out;
            out.reserve(replacement.size());

            for (std::size_t idx = 0; idx < after.size(); ++idx) {
                out.append(after[idx]);
                if (idx + 1 == after.size()) {
                    break;
                }

                auto ending = fallback;
                if (aligned[idx] && *aligned[idx] < endings.size()) {
                    ending = endings[*aligned[idx]];
                }
                out.append(ending);
            }

            return out;
        }

        // ---- The view-matching pipeline (mirrors the JS `matchView`) ---------------

        [[nodiscard]] std::vector<byte_match> match_view(std::string_view source, std::string_view old_string) {
            auto const lf     = make_lf_view(source);
            auto const search = normalize_newlines(old_string);

            std::vector<byte_match> matches;
            if (auto exact = find_occurrences(lf.text, search); !exact.empty()) {
                matches = std::move(exact);
            } else if (auto typographic = find_typographic(lf.text, search); !typographic.empty()) {
                matches = std::move(typographic);
            } else {
                matches = find_line_occurrences(lf.text, search);
            }

            for (auto& match : matches) {
                match.start += count_before(lf.removed, match.start);
                match.end   += count_before(lf.removed, match.end);
            }

            return matches;
        }

        // ---- The miss hint (mirrors the JS `missHint`) -----------------------------

        [[nodiscard]] std::string
        miss_hint(std::string_view source, std::string_view old_string, std::string_view new_string) {
            auto const view        = normalize_newlines(source);
            auto const replacement = normalize_newlines(new_string);

            // #1: newString is already in the file.
            {
                auto const trimmed       = rstrip_view(replacement);
                auto       trimmed_front = trimmed;
                while (!trimmed_front.empty() && (trimmed_front.front() == ' ' || trimmed_front.front() == '\t')) {
                    trimmed_front.remove_prefix(1);
                }

                auto const normalized_view        = normalize_for_match(view);
                auto const normalized_replacement = normalize_for_match(replacement);
                if (trimmed_front.size() >= 20 && normalized_view.contains(normalized_replacement)) {
                    return "newString is already in the file, so this edit may already be applied.";
                }
            }

            auto const distinct = [](std::string_view line) {
                return std::ranges::any_of(line, [](char const ch) {
                    auto const c = static_cast<std::uint8_t>(ch);
                    return std::isalnum(c) != 0 || (c & 0x80U) != 0;
                });
            };

            std::vector<std::string_view> lines;
            for (std::size_t pos = 0;;) {
                auto const eol = view.find('\n', pos);
                if (eol == std::string_view::npos) {
                    lines.emplace_back(std::string_view{view}.substr(pos));
                    break;
                }
                lines.emplace_back(std::string_view{view}.substr(pos, eol - pos));
                pos = eol + 1;
            }

            std::vector<std::string_view> search_lines;
            for (std::size_t pos = 0;;) {
                auto const eol = old_string.find('\n', pos);
                if (eol == std::string_view::npos) {
                    search_lines.emplace_back(old_string.substr(pos));
                    break;
                }
                search_lines.emplace_back(old_string.substr(pos, eol - pos));
                pos = eol + 1;
            }

            std::vector<std::string> line_keys;
            line_keys.reserve(lines.size());
            for (auto const line : lines) {
                line_keys.push_back(normalized_line_key(line));
            }

            std::vector<std::string> search_keys;
            search_keys.reserve(search_lines.size());
            for (auto const line : search_lines) {
                search_keys.push_back(normalized_line_key(line));
            }

            std::unordered_map<std::string, std::vector<std::size_t>> positions;
            positions.reserve(lines.size());
            for (std::size_t i = 0; i < line_keys.size(); ++i) {
                if (!distinct(line_keys[i])) {
                    continue;
                }
                positions[line_keys[i]].push_back(i);
            }

            std::map<std::ptrdiff_t, std::size_t> votes;
            std::size_t                           wanted{};
            for (std::size_t offset = 0; offset < search_keys.size(); ++offset) {
                auto const& key = search_keys[offset];
                if (!distinct(key)) {
                    continue;
                }
                ++wanted;

                auto const found = positions.find(key);
                if (found == positions.end()) {
                    continue;
                }

                for (auto const index : found->second) {
                    votes[static_cast<std::ptrdiff_t>(index) - static_cast<std::ptrdiff_t>(offset)]++;
                }
            }

            std::ptrdiff_t best_start{};
            std::size_t    best_count{};
            for (auto const& [start, count] : votes) {
                if (count > best_count) {
                    best_start = start;
                    best_count = count;
                }
            }

            auto const minimum_votes = (wanted / 2) + (wanted % 2);
            if (best_count == 0 || best_count < minimum_votes) [[unlikely]] {
                return {};
            }

            std::vector<std::size_t> matched;
            for (std::size_t offset = 0; offset < search_keys.size(); ++offset) {
                auto const& key   = search_keys[offset];
                auto const  index = best_start + static_cast<std::ptrdiff_t>(offset);

                if (!key.empty() && index >= 0 && static_cast<std::size_t>(index) < line_keys.size() &&
                    line_keys[static_cast<std::size_t>(index)] == key)
                {
                    matched.push_back(static_cast<std::size_t>(index));
                }
            }

            if (matched.empty()) [[unlikely]] {
                return {};
            }

            constexpr std::size_t hint_lines       = 12;
            constexpr std::size_t hint_line_length = 200;

            auto const from      = matched.front();
            auto const available = lines.size() - from;
            auto const to        = std::min(matched.back() + 1, from + std::min(hint_lines, available));

            std::string hint = "The closest lines in the file:";
            for (std::size_t i = from; i < to; ++i) {
                auto const line  = lines[i];
                auto const shown = line.size() > hint_line_length
                                     ? std::string{line.substr(0, hint_line_length)} + "\xE2\x80\xA6"
                                     : std::string{line};

                hint += '\n';
                hint += std::to_string(i + 1);
                hint += ": ";
                hint += shown;
            }

            return hint;
        }

        // ---- Diff output -----------------------------------------------------------

        [[nodiscard]] std::string unified_diff(std::string_view path, std::string_view before, std::string_view after) {
            namespace fs = std::filesystem;
            std::error_code ec;
            auto const      base = fs::temp_directory_path(ec);
            if (ec) {
                throw soft_error{"Cannot locate temporary directory: " + ec.message() + "\n"};
            }
            static std::atomic_uint64_t sequence{};
            auto const                  stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            fs::path                    directory;
            bool                        created = false;
            for (int attempt = 0; attempt < 32; ++attempt) {
                directory = base / ("prompt-diff-" + std::to_string(stamp) + "-" +
                                    std::to_string(sequence.fetch_add(1, std::memory_order_relaxed)));
                ec.clear();
                if (fs::create_directory(directory, ec)) {
                    created = true;
                    break;
                }
                if (ec && ec != std::errc::file_exists) {
                    throw soft_error{"Cannot create temporary diff directory: " + ec.message() + "\n"};
                }
            }
            if (!created) {
                throw soft_error{"Cannot create temporary diff directory.\n"};
            }

            struct cleanup_guard {
                fs::path const* path;

                ~cleanup_guard() noexcept {
                    std::error_code ignored;
                    fs::remove_all(*path, ignored);
                }
            } const cleanup{&directory};

            fs::permissions(directory, fs::perms::owner_all, fs::perm_options::replace, ec);
            if (ec) {
                throw soft_error{"Cannot secure temporary diff directory: " + ec.message() + "\n"};
            }

            auto const write_temp = [](fs::path const& file, std::string_view content) {
                if (content.size() > static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max())) {
                    throw soft_error{"Diff input is too large.\n"};
                }
                std::ofstream out(file, std::ios::binary);
                if (!out) {
                    throw soft_error{"Cannot open diff input.\n"};
                }
                out.write(content.data(), static_cast<std::streamsize>(content.size()));
                out.close();
                if (!out) {
                    throw soft_error{"Cannot write diff input.\n"};
                }
            };

            auto const old_file = directory / "old";
            auto const new_file = directory / "new";
            write_temp(old_file, before);
            write_temp(new_file, after);
            // `run_script` hands the first extra to `bash -c` as `$0` (the script
            // name), so the real arguments must start after a dummy. Without it the
            // diff compared the new file against the live path and printed the
            // change backwards.
            std::array<std::string, 4> const diff_args{
              "edit-diff",
              old_file.string(),
              new_file.string(),
              std::string{path},
            };
            auto const result = dana::process::run_script(
              R"(diff -u --label "a/$3" --label "b/$3" -- "$1" "$2")",
              diff_args,
              {},
              std::chrono::seconds{10});
            return result.stdout_data;
        }

        // ---- File reading and writing ---------------------------------------------

        [[nodiscard]] std::string strip_cr(std::string_view s) {
            std::string out{s};
            std::erase(out, '\r');
            return out;
        }

        [[nodiscard]] std::string read_checked(std::string_view path) {
            std::error_code ec;

            auto const exists = std::filesystem::exists(path, ec);
            if (ec) [[unlikely]] {
                throw soft_error{std::format("Cannot access {}: {}\n", path, ec.message())};
            }
            if (!exists) [[unlikely]] {
                throw soft_error{std::format("File not found: {}\n", path)};
            }

            auto const is_directory = std::filesystem::is_directory(path, ec);
            if (ec) [[unlikely]] {
                throw soft_error{std::format("Cannot inspect {}: {}\n", path, ec.message())};
            }
            if (is_directory) [[unlikely]] {
                throw soft_error{std::format("Path is a directory, not a file: {}\n", path)};
            }

            return read_file(path);
        }

        // Write in a sibling temporary directory, then rename the completed file over
        // the destination. This avoids truncating the original if writing fails. The
        // replacement is atomic on the usual local POSIX/Windows filesystems. Basic
        // permission bits are retained; ACLs, extended attributes, and hard-link
        // relationships are not preserved by replacing an inode.
        void write_file_atomically(std::string_view path, std::string_view contents) {
            namespace fs = std::filesystem;

            if (contents.size() > static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max())) [[unlikely]] {
                throw soft_error{std::format("Replacement file is too large to write: {}\n", path)};
            }

            std::error_code ec;
            auto const      destination = fs::canonical(fs::path{path}, ec);
            if (ec) {
                throw soft_error{std::format("Cannot resolve {}: {}\n", path, ec.message())};
            }

            auto const original_status = fs::status(destination, ec);
            if (ec) [[unlikely]] {
                throw soft_error{std::format("Cannot inspect {}: {}\n", path, ec.message())};
            }
            auto const original_permissions = original_status.permissions();

            static std::atomic_uint64_t sequence{};
            auto const                  timestamp =
              static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());

            fs::path temporary_directory;
            bool     created{};
            for (int attempt = 0; attempt < 32; ++attempt) {
                temporary_directory  = destination;
                temporary_directory += ".tmp.";
                temporary_directory += std::to_string(timestamp);
                temporary_directory += ".";
                temporary_directory += std::to_string(sequence.fetch_add(1, std::memory_order_relaxed));

                ec.clear();
                if (fs::create_directory(temporary_directory, ec)) {
                    created = true;
                    break;
                }
                if (ec && ec != std::errc::file_exists) [[unlikely]] {
                    throw soft_error{std::format("Cannot create temporary file for {}: {}\n", path, ec.message())};
                }
            }

            if (!created) [[unlikely]] {
                throw soft_error{std::format("Cannot create a unique temporary file for {}.\n", path)};
            }

            auto const temporary_file = temporary_directory / "replacement";

            struct cleanup_guard {
                fs::path const* file;
                fs::path const* directory;

                ~cleanup_guard() noexcept {
                    std::error_code ignored;
                    fs::remove(*file, ignored);
                    fs::remove(*directory, ignored);
                }
            } const cleanup{.file = &temporary_file, .directory = &temporary_directory};

            {
                std::ofstream output(temporary_file, std::ios::binary | std::ios::out);
                if (!output) [[unlikely]] {
                    throw soft_error{std::format("Cannot open temporary file for {} for writing.\n", path)};
                }

                output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
                output.flush();
                if (!output) [[unlikely]] {
                    throw soft_error{std::format("Failed writing temporary file for {}.\n", path)};
                }

                output.close();
                if (!output) [[unlikely]] {
                    throw soft_error{std::format("Failed closing temporary file for {}.\n", path)};
                }
            }

            if (original_permissions != fs::perms::unknown) {
                fs::permissions(temporary_file, original_permissions, fs::perm_options::replace, ec);
                if (ec) [[unlikely]] {
                    throw soft_error{
                      std::format("Cannot preserve permissions while editing {}: {}\n", path, ec.message())};
                }
            }

#ifdef _WIN32
            if (!::MoveFileExW(temporary_file.c_str(),
                               destination.c_str(),
                               MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) [[unlikely]]
            {
                auto const error = std::error_code(static_cast<int>(::GetLastError()), std::system_category());
                throw soft_error{"Cannot replace " + path + ": " + error.message() + "\n"};
            }
#else
            fs::rename(temporary_file, destination, ec);
            if (ec) [[unlikely]] {
                throw soft_error{std::format("Cannot replace {}: {}\n", path, ec.message())};
            }
#endif
        }

        template <typename Replace>
        [[nodiscard]] std::string
        apply_replacements(std::string_view source, std::span<byte_match const> matches, Replace const& replace) {
            std::string result{source};

            // Apply from the end so earlier byte offsets remain valid.
            for (auto const& match : std::views::reverse(matches)) {
                auto const replacement = std::invoke(replace, match);
                result.replace(match.start, match.end - match.start, replacement);
            }

            return result;
        }

    } // namespace

    static node_task execute_edit() {
        // Validates --head and accepts --num/--numbered for consistency with the
        // other file prompts; --input-head doubles as the scan limit below.
        auto const opts = file_options_or_throw();

        std::string                path;
        std::optional<std::string> old_string;
        std::optional<std::string> new_string;
        std::optional<std::string> old_file;
        std::optional<std::string> new_file;
        std::optional<std::size_t> line_number;
        std::optional<std::size_t> end_number;
        std::optional<std::string> symbol_name;
        std::optional<std::string> expect_text;
        bool                       replace_all{};
        bool                       dry_run{};
        bool                       show_diff{};
        bool                       allow_syntax_errors{};
        bool                       path_set{};
        // Reported back to the model so line-mode edits in the same batch stay valid.
        std::optional<std::size_t> applied_line_start;
        std::optional<std::size_t> applied_line_end;
        std::optional<std::size_t> first_match_line;
        std::string                relocation_note;

        std::size_t i{};
        while (i < context.args().size()) {
            auto const arg = context.args()[i];

            if ((arg == "--head" || arg == "--input-head")) {
                i += 2;
                continue;
            }
            if (is_number_flag(arg)) {
                ++i;
                continue;
            }
            if (arg == "--old") {
                if (i + 1 >= context.args().size()) [[unlikely]] {
                    throw usage_error{"--old requires a value.\n"};
                }
                old_string  = std::string{context.args()[i + 1]};
                i          += 2;
                continue;
            }
            if (arg == "--new") {
                if (i + 1 >= context.args().size()) [[unlikely]] {
                    throw usage_error{"--new requires a value.\n"};
                }
                new_string  = std::string{context.args()[i + 1]};
                i          += 2;
                continue;
            }
            if (arg == "--old-file") {
                if (i + 1 >= context.args().size()) [[unlikely]] {
                    throw usage_error{"--old-file requires a path.\n"};
                }
                old_file  = std::string{context.args()[i + 1]};
                i        += 2;
                continue;
            }
            if (arg == "--new-file") {
                if (i + 1 >= context.args().size()) [[unlikely]] {
                    throw usage_error{"--new-file requires a path.\n"};
                }
                new_file  = std::string{context.args()[i + 1]};
                i        += 2;
                continue;
            }
            if (arg == "--line") {
                if (i + 1 >= context.args().size()) [[unlikely]] {
                    throw usage_error{"--line requires a line number.\n"};
                }
                line_number  = parse_line_number(context.args()[i + 1], "--line");
                i           += 2;
                continue;
            }
            if (arg == "--end") {
                if (i + 1 >= context.args().size()) [[unlikely]] {
                    throw usage_error{"--end requires a line number.\n"};
                }
                end_number  = parse_line_number(context.args()[i + 1], "--end");
                i          += 2;
                continue;
            }
            if (arg == "--symbol") {
                if (i + 1 >= context.args().size()) [[unlikely]] {
                    throw usage_error{"--symbol requires a name.\n"};
                }
                symbol_name  = std::string{context.args()[i + 1]};
                i           += 2;
                continue;
            }
            if (arg == "--expect") {
                if (i + 1 >= context.args().size()) [[unlikely]] {
                    throw usage_error{"--expect requires a value.\n"};
                }
                expect_text  = std::string{context.args()[i + 1]};
                i           += 2;
                continue;
            }
            if (arg == "--all" || arg == "--replace-all") {
                replace_all = true;
                ++i;
                continue;
            }
            if (arg == "--diff") {
                show_diff = true;
                ++i;
                continue;
            }
            if (arg == "--dry-run") {
                dry_run = true;
                ++i;
                continue;
            }
            if (arg == "--allow-syntax-errors") {
                allow_syntax_errors = true;
                ++i;
                continue;
            }
            if (arg.size() > 1 && arg.front() == '-') [[unlikely]] {
                throw usage_error{"Unknown option: " + std::string{arg} + "\n"};
            }
            if (path_set) [[unlikely]] {
                throw usage_error{"Only one <path> may be given.\n"};
            }

            path     = std::string{arg};
            path_set = true;
            ++i;
        }

        if (!path_set) [[unlikely]] {
            throw usage_error{"Missing <path>.\n"};
        }
        if (symbol_name) {
            if (line_number || end_number) [[unlikely]] {
                throw usage_error{"--symbol and --line/--end are mutually exclusive.\n"};
            }
            if (old_string || old_file) [[unlikely]] {
                throw usage_error{"--symbol and --old/--old-file are mutually exclusive.\n"};
            }
            if (expect_text) [[unlikely]] {
                throw usage_error{"--expect requires --line.\n"};
            }
            if (replace_all) [[unlikely]] {
                throw usage_error{"--all cannot be combined with --symbol.\n"};
            }
        } else if (line_number) {
            if (old_string || old_file) [[unlikely]] {
                throw usage_error{"--line and --old/--old-file are mutually exclusive.\n"};
            }
            if (replace_all) [[unlikely]] {
                throw usage_error{"--all cannot be combined with --line.\n"};
            }
            if (end_number && *end_number < *line_number) [[unlikely]] {
                throw usage_error{"--end must be greater than or equal to --line.\n"};
            }
        } else {
            if (end_number) [[unlikely]] {
                throw usage_error{"--end requires --line.\n"};
            }
            if (expect_text) [[unlikely]] {
                throw usage_error{"--expect requires --line.\n"};
            }
            if (!old_string && !old_file) [[unlikely]] {
                throw usage_error{"Provide --old <text> or --old-file <path>, or --line N.\n"};
            }
        }
        if (old_string && old_file) [[unlikely]] {
            throw usage_error{"--old and --old-file are mutually exclusive.\n"};
        }
        if (new_string && new_file) [[unlikely]] {
            throw usage_error{"--new and --new-file are mutually exclusive.\n"};
        }
        if (!new_string && !new_file) [[unlikely]] {
            throw usage_error{"Provide --new <text> or --new-file <path>.\n"};
        }
        if (old_file && *old_file == "-" && new_file && *new_file == "-") [[unlikely]] {
            throw usage_error{"Only one of --old-file - / --new-file - can read stdin.\n"};
        }

        auto const read_arg = [&](std::optional<std::string> const& inline_text,
                                  std::optional<std::string> const& from_path,
                                  std::string_view                  what) -> std::string {
            if (inline_text) {
                return *inline_text;
            }

            // The option validation above guarantees from_path is engaged here.
            if (*from_path == "-") {
                if (context.input().spent() || !context.input().piped()) [[unlikely]] {
                    throw usage_error{"--" + std::string{what} + "-file - requires piped stdin.\n"};
                }

                std::string text{context.input().text()};
                context.input().spend();
                return text;
            }

            return read_checked(*from_path);
        };

        auto const new_text = read_arg(new_string, new_file, "new");

        std::string old_text;
        if (!line_number && !symbol_name) {
            old_text = read_arg(old_string, old_file, "old");
            if (old_text.empty()) [[unlikely]] {
                throw usage_error{"oldString must not be empty; provide a non-empty anchor.\n"};
            }
            if (old_text == new_text) {
                // A no-op is not a failure: reporting it as one makes the loop treat
                // any later "done" as premature. Say so and succeed.
                std::string const message = "No change: old and new text are identical (" + path + ")\n";
                context.set_no_clipboard(true);
                co_yield message;
                co_return;
            }
        }

        auto const source = read_checked(path);

        std::string replaced;
        std::size_t replacements = 1;
        bool        endings_only = false;

        if (symbol_name) {
            auto const language = syntax::language_id_for_path(path);
            if (language == syntax::language_id::none) {
                throw soft_error{"edit: --symbol is not supported for " + path + "\n"};
            }
            auto doc = syntax::document::parse(syntax::language_name(language), source);
            if (!doc.has_value()) [[unlikely]] {
                throw soft_error{"edit: could not parse " + path + "\n"};
            }

            std::vector<syntax::symbol> matches;
            auto const                  wanted = std::string_view{*symbol_name};
            syntax::for_each_symbol(*doc, [&](syntax::symbol const& sym) {
                if (sym.name(source) != wanted) {
                    return;
                }
                auto const duplicate = std::ranges::any_of(matches, [&](syntax::symbol const& existing) {
                    return existing.start_byte == sym.start_byte && existing.end_byte == sym.end_byte;
                });
                if (!duplicate) {
                    matches.push_back(sym);
                }
            });
            if (matches.empty()) [[unlikely]] {
                throw soft_error{"edit: symbol not found in " + path + ": " + *symbol_name + "\n"};
            }
            if (matches.size() > 1) [[unlikely]] {
                std::string where;
                for (auto const& match : matches) {
                    if (!where.empty()) {
                        where += ", ";
                    }
                    where += std::to_string(match.start_line);
                }
                throw soft_error{"edit: symbol '" + *symbol_name + "' is ambiguous in " + path + " (lines " + where +
                                 "); use --line or --old\n"};
            }

            auto const&       sym      = matches.front();
            auto const        begin    = static_cast<std::size_t>(sym.start_byte);
            auto const        end      = static_cast<std::size_t>(sym.end_byte);
            auto const        region   = std::string_view{source}.substr(begin, end - begin);
            auto const        file_end = line_ending(source, lf_only);
            std::string const replacement =
              with_region_endings(region, normalize_newlines(new_text), line_ending(region, file_end));

            replaced = std::string{source};
            replaced.replace(begin, end - begin, replacement);
            if (replaced == source) {
                co_yield "No change: the edit leaves " + path + " unchanged.\n";
                context.set_no_clipboard(true);
                co_return;
            }
            first_match_line = sym.start_line;
            replacements     = 1;
        } else if (line_number) {
            // Line mode: replace a 1-based line range without repeating its text.
            // The model read the file with numbered lines, so it can name the lines
            // it wants to change and send only the replacement.
            auto const        lines      = split_lines(source);
            std::size_t       start_line = *line_number;
            std::size_t const span       = end_number.value_or(*line_number) - *line_number;
            bool              relocated  = false;

            // An earlier edit in the same batch shifts the lines, so the model's
            // snapshot can be stale. `--expect` (or a past-the-end line) lets us
            // relocate to the line that still carries that prefix instead of
            // forcing a full re-read.
            auto const region_starts_with_expect = [&] {
                auto const& line = lines.at(start_line - 1);
                return std::string_view{source}.substr(line.start, line.end - line.start).starts_with(*expect_text);
            };
            bool const needs_relocate =
              start_line > lines.size() || (expect_text.has_value() && !region_starts_with_expect());
            if (needs_relocate) {
                if (!expect_text) {
                    throw soft_error{
                      std::format("Line {} is past the end of {} ({} lines).\n", start_line, path, lines.size())};
                }
                auto const candidates = prefix_line_matches(lines, *expect_text);
                if (candidates.empty()) {
                    throw soft_error{"Line " + std::to_string(start_line) + " of " + path +
                                     " does not start with --expect, and no line does; re-read the file before "
                                     "editing.\n"};
                }
                if (candidates.size() > 1) {
                    std::string where;
                    for (std::size_t const candidate : candidates) {
                        if (!where.empty()) {
                            where += ", ";
                        }
                        where += std::to_string(candidate);
                    }
                    throw soft_error{"--expect matches lines " + where + " of " + path +
                                     "; pass a unique prefix, re-read the file, or use --old.\n"};
                }
                start_line = candidates.front();
                relocated  = true;
            }

            std::size_t const end_line = start_line + span;
            if (end_line > lines.size()) [[unlikely]] {
                throw soft_error{
                  std::format("Line {} is past the end of {} ({} lines).\n", end_line, path, lines.size())};
            }
            auto const&            first = lines.at(start_line - 1);
            auto const&            last  = lines.at(end_line - 1);
            std::string_view const content{source};
            std::string_view const region = content.substr(first.start, last.end - first.start);

            auto const  file_ending = line_ending(source, lf_only);
            std::string replacement =
              with_region_endings(region, normalize_newlines(new_text), line_ending(region, file_ending));
            // Keep the newline that ended the replaced range, unless the caller is
            // deleting the lines outright.
            if (last.has_newline && !replacement.empty() && !replacement.ends_with('\n')) {
                replacement += line_ending(region, file_ending);
            }

            if (replacement == region) {
                co_yield "No change: the edit leaves " + path + " unchanged.\n";
                context.set_no_clipboard(true);
                co_return;
            }

            replaced = std::string{source};
            replaced.replace(first.start, last.end - first.start, replacement);

            applied_line_start = start_line;
            applied_line_end   = end_line;
            if (relocated) {
                relocation_note = std::format("relocated line {} -> {};", *line_number, start_line);
            }
        } else {
            // --head limits matching to the first N newline-terminated lines.
            std::string_view scan_view{source};
            if (opts.head_lines) {
                std::size_t line_count{};
                std::size_t pos{};

                while (pos < source.size() && line_count < *opts.head_lines) {
                    if (source[pos] == '\n') {
                        ++line_count;
                    }
                    ++pos;
                }

                scan_view = scan_view.substr(0, pos);
            }

            // A pure CR-removal/addition edit intentionally uses raw-byte matching so
            // callers can explicitly change line-ending bytes.
            endings_only = strip_cr(old_text) == strip_cr(new_text);

            std::vector<byte_match> matches;
            if (endings_only) {
                matches = find_occurrences(scan_view, old_text);
            } else {
                matches = match_view(scan_view, old_text);
            }

            if (matches.empty()) [[unlikely]] {
                auto const  hint    = miss_hint(scan_view, old_text, new_text);
                std::string message = "Could not find oldString in " + path + ".";
                if (!hint.empty()) {
                    message += "\n\n";
                    message += hint;
                }
                message += '\n';
                throw soft_error{std::move(message)};
            }

            auto const source_lines = split_lines(source);
            first_match_line        = line_of_offset(source_lines, matches.front().start);

            if (matches.size() > 1 && !replace_all) [[unlikely]] {
                std::string where;
                for (auto const& match : matches) {
                    if (!where.empty()) {
                        where += ", ";
                    }
                    where += std::to_string(line_of_offset(source_lines, match.start));
                }
                throw soft_error{
                  "Found " + std::to_string(matches.size()) + " matches at lines " + where + " of " + path +
                  "; pass --all to replace every occurrence, add surrounding context, or use --line.\n"};
            }

            if (endings_only) {
                replaced = apply_replacements(source, matches, [&](byte_match const&) {
                    return new_text;
                });
            } else {
                auto const normalized_replacement = normalize_newlines(new_text);
                auto const file_ending            = line_ending(source, lf_only);

                replaced = apply_replacements(source, matches, [&](byte_match const& match) {
                    auto const region = std::string_view{source}.substr(match.start, match.end - match.start);

                    return with_region_endings(region, normalized_replacement, line_ending(region, file_ending));
                });
            }

            if (replaced == source) {
                co_yield endings_only ? "No change: " + path + " already has those line endings.\n"
                                      : "No change: the edit leaves " + path + " unchanged.\n";
                context.set_no_clipboard(true);
                co_return;
            }

            replacements = matches.size();
        }

        if (!allow_syntax_errors) {
            auto const errors = toolkit::introduced_syntax_errors(path, source, replaced);
            if (!errors.empty()) {
                throw soft_error{
                  "edit: syntax error(s) introduced in " + path + ":\n" + toolkit::format_syntax_diagnostics(errors) +
                  "Pass --allow-syntax-errors to write anyway.\n"};
            }
        }

        std::string diff;
        if (show_diff) {
            diff = unified_diff(path, source, replaced);
        }

        if (!dry_run) {
            write_file_atomically(path, replaced);
        }

        std::string status  = dry_run ? "[dry-run] " : "";
        status             += "Edited ";
        status             += path;
        if (!relocation_note.empty()) {
            status += ' ';
            status += relocation_note;
        }
        if (applied_line_start) {
            status += std::format(" (lines {}-{})", *applied_line_start, *applied_line_end);
        } else {
            status += " (";
            status += std::to_string(replacements);
            status += " replacement";
            if (replacements != 1) {
                status += 's';
            }
            status += ')';
            if (first_match_line) {
                status += std::format(" at line {}", *first_match_line);
            }
        }
        // Report the new total so line-mode edits can keep their numbers valid.
        status += std::format("; file now {} lines", split_lines(replaced).size());
        status += '\n';

        if (show_diff && !diff.empty()) {
            status += '\n';
            status += diff;
        }

        co_yield status;
        context.set_no_clipboard(true);
    }

    static std::string render_help_edit() {
        std::string out;
        out += file_usage_help(
          "edit",
          "[--old <text> | --line N [--end M] | --symbol NAME] --new <text> [--all] [--diff] [--dry-run]");
        out += R"EOF(
Find text in a file and replace it. The file is edited in place.

Three ways to name the region:

  --old <text>             Replace exact text (the default).
  --symbol NAME            Replace the full declaration of a symbol in the file.
  --line N [--end M]       Replace lines N..M (1-based, inclusive; M defaults to N)
                           without repeating their content. `read` numbers every
                           line, so use those numbers. --expect <text> optionally
                           requires the region to still start with <text>; if the
                           snapshot shifted (an earlier edit changed the line
                           count) the harness relocates to the matching line
                           automatically instead of failing.

Matching: exact first, then typographic variants (curly quotes, dashes, non-
breaking spaces), then line-wise trailing-whitespace tolerance. Line endings
(CRLF/LF) are preserved. To change line endings themselves, make --old and
--new differ only in \r.

Without --all, the old text must appear exactly once. With --all, every
occurrence is replaced. --all cannot be combined with --line.

Options:
  --old <text>             The text to find (must not be empty).
  --symbol NAME            Replace the full declaration of a symbol in the file.
  --line N                 Replace line N (1-based) instead of matching text.
  --end M                  Last line of the --line range (default: N).
  --expect <text>          With --line: require the region to start with this.
  --new <text>             The replacement text (empty deletes the region).
  --old-file <path>        Read the old text from a file (`-` = stdin).
  --new-file <path>        Read the new text from a file (`-` = stdin).
  --all, --replace-all     Replace every occurrence, not just a unique one.
  --diff                   Also print a unified diff of the change.
  --dry-run                Scan and report, but do not write the file.
  --allow-syntax-errors    Write even when the edit introduces syntax errors.
)EOF";
        out += file_options_help("the scan region (--input-head limits how many lines are searched)");
        return out;
    }

    namespace {
        std::string edit_guidance(catalog_context const& /*ctx*/) {
            return "- You may modify files. Read a file before changing it, prefer a targeted\n"
                   "  edit over rewriting, and verify your change when a check is available.\n"
                   "- Use `edit` for a targeted change and `write` to create or replace a whole file.\n"
                   "- `read` numbers every line. To change a few lines, call `edit` with `line`/`end`\n"
                   "  and `new` (plus optional `expect`) instead of repeating the old text.\n"
                   "- `edit` also accepts exact `old`/`new` text; `--all` replaces every occurrence.\n"
                   "- Edits that introduce syntax errors are rejected by default; use\n"
                   "  `--allow-syntax-errors` only for intentional intermediate edits.\n";
        }

        // A line-mode edit without `expect`/`old` is only safe when the file was
        // read in this run and has not changed since. The guard owns this rule;
        // the agent loop only knows the descriptor has a guard.
        bool edit_guard(tool_call::call const& call, tool_hook_context const& ctx, std::string& reason) {
            if (!call.input.contains("line") || call.input.contains("expect") || call.input.contains("old") ||
                call.input.contains("old-file"))
            {
                return true;
            }
            auto const paths = tool_call::input_strings(call.input, "path");
            if (paths.empty()) {
                return true;
            }
            std::string const& path  = paths.front();
            std::string const  key   = fs::path_key(path);
            auto const&        state = file_read_state_for(ctx);
            auto const         it    = state.versions.find(key);
            if (it == state.versions.end()) {
                reason =
                  "edit: read " + path + " before a line edit, or pass `expect`/`old` so a stale line fails loudly\n";
                return false;
            }
            if (it->second != fs::file_stamp(key)) {
                reason = "edit: " + path + " changed since it was read; read it again, or pass `expect`/`old`\n";
                return false;
            }
            return true;
        }

        std::string edit_title(tool_title_context const& ctx) {
            auto const operand = first_title_operand(
              ctx.args,
              {"--old",
               "--new",
               "--symbol",
               "--line",
               "--end",
               "--expect",
               "--old-file",
               "--new-file",
               "--input-head",
               "--head"});
            if (!operand.empty()) {
                return "Edit " + title_basename(operand);
            }
            return "Edit file";
        }
    } // namespace

    // NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
    DANA_TOOL({
      .name              = "edit",
      .summary           = "Replace text in a file: --old/--new, or --line/--end with --new to avoid repeating "
                           "the old text; --all for every occurrence, --diff to show the change.",
      .tool_summary      = "Replace text in a file: exact `old` text, or a 1-based `line`/`end` range, with `new`. "
                           "Line mode avoids repeating the old content; `expect` guards a stale snapshot.",
      .render_help_fn    = &render_help_edit,
      .step_fn           = &execute_edit,
      .title_fn          = &edit_title,
      .permission_action = "edit",
      .edits_files       = true,
      .input             = schema::make_input(
        {
          schema::str_flag("old", "The exact text to find (must not be empty).", "TEXT"),
          schema::str_flag("symbol", "Replace the full declaration of this symbol by name.", "NAME"),
          schema::int_flag("line", "Replace this 1-based line instead of matching text."),
          schema::int_flag("end", "Last line of the `line` range (default: `line`)."),
          schema::str_flag("expect", "With `line`: require the region to start with this text.", "TEXT"),
          schema::str_flag("new", "The replacement text; empty deletes the region.", "TEXT"),
          schema::str_flag("old-file", "Read the old text from this file instead of `old`.", "PATH"),
          schema::str_flag("new-file", "Read the replacement text from this file instead of `new`.", "PATH"),
          schema::bool_flag("all", "Replace every occurrence, not just a unique one."),
          schema::bool_flag("diff", "Also print a unified diff of the change."),
          schema::bool_flag("dry-run", "Scan and report, but do not write the file."),
          schema::bool_flag("allow-syntax-errors", "Write even when the edit introduces syntax errors."),
          schema::int_flag("input-head", "Only search the first N lines."),
        },
        {schema::argument("path", "The file to edit.", true)}),
      .guidance_fn = &edit_guidance,
      .guard_fn    = &edit_guard,
      .category    = dana::tool_category::code,
      .required    = access::write,
    });

} // namespace dana
