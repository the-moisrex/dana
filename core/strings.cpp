#include "strings.hpp"

#include "../runtime/embed.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>

namespace dana::text {

    std::string rstrip_newlines(std::string_view s) {
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) {
            s.remove_suffix(1);
        }
        return std::string(s);
    }

    std::string_view strip_newlines(std::string_view s) {
        while (!s.empty() && s.front() == '\n') {
            s.remove_prefix(1);
        }
        while (!s.empty() && s.back() == '\n') {
            s.remove_suffix(1);
        }
        return s;
    }

    bool append_block(std::string& text, std::string_view block) {
        block = strip_newlines(block);
        if (block.empty()) {
            return false;
        }
        if (!text.empty()) {
            while (!text.empty() && text.back() == '\n') {
                text.pop_back();
            }
            text += "\n\n";
        }
        text.append(block);
        text += '\n';
        return true;
    }

    std::string rstrip(std::string_view s, char c) {
        while (!s.empty() && s.back() == c) {
            s.remove_suffix(1);
        }
        return std::string(s);
    }

    std::string trim(std::string_view s) {
        return std::string(trim_view(s));
    }

    std::string lstrip(std::string_view s) {
        return std::string(lstrip_view(s));
    }

    std::string rstrip_whitespace(std::string_view s) {
        return std::string(rstrip_view(s));
    }

    std::string trim_lines(std::string_view s) {
        std::string out;
        std::size_t pos = 0;
        while (pos <= s.size()) {
            std::size_t const      nl   = s.find('\n', pos);
            bool const             last = nl == std::string_view::npos;
            std::string_view const line = last ? s.substr(pos) : s.substr(pos, nl - pos);
            out.append(trim_view(line));
            if (last) {
                break;
            }
            out += '\n';
            pos  = nl + 1;
        }
        return std::string(strip_trailing_newlines_view(out));
    }

    std::string lower(std::string_view s) {
        std::string out(s);
        for (char& c : out) {
            c = static_cast<char>(std::tolower(static_cast<std::uint8_t>(c)));
        }
        return out;
    }

    std::string replace_all(std::string text, std::string_view needle, std::string_view replacement) {
        if (needle.empty()) {
            return text;
        }
        std::size_t position = 0;
        while ((position = text.find(needle, position)) != std::string::npos) {
            text.replace(position, needle.size(), replacement);
            position += replacement.size();
        }
        return text;
    }

    std::string title_from_input(std::string_view text, std::size_t max) {
        // Split into whitespace-separated tokens, dropping the leading chain
        // tokens. A token that starts with '.' or '-' is a prompt/flag, not the
        // user's words; once the first real token appears, keep the rest.
        std::vector<std::string> kept;
        std::size_t              pos     = 0;
        bool                     started = false;
        while (pos < text.size()) {
            while (pos < text.size() && std::isspace(static_cast<std::uint8_t>(text[pos])) != 0) {
                ++pos;
            }
            std::size_t const begin = pos;
            while (pos < text.size() && std::isspace(static_cast<std::uint8_t>(text[pos])) == 0) {
                ++pos;
            }
            if (begin == pos) {
                break;
            }
            std::string_view const token = text.substr(begin, pos - begin);
            bool const             flag  = token.front() == '.' || token.front() == '-';
            if (!started) {
                if (flag) {
                    continue;
                }
                started = true;
            } else if (flag) {
                // A later chain token ends the user's prose.
                break;
            }
            kept.emplace_back(token);
        }

        std::string out;
        for (auto const& word : kept) {
            if (!out.empty()) {
                out += ' ';
            }
            out += word;
        }
        if (out.size() <= max) {
            return out;
        }
        // Truncate at the last space before the cap so the title does not split
        // a word, then add an ellipsis.
        std::size_t cut = out.rfind(' ', max);
        if (cut == std::string::npos || cut == 0) {
            cut = max;
        }
        out.resize(cut);
        while (!out.empty() && out.back() == ' ') {
            out.pop_back();
        }
        out += "…";
        return out;
    }

    std::vector<std::string> split_lines(std::string_view s, bool keep_blank) {
        std::vector<std::string> out;
        std::size_t              start = 0;
        while (start <= s.size()) {
            std::size_t const      end = s.find('\n', start);
            std::string_view const line =
              s.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
            if (keep_blank || !line.empty()) {
                out.emplace_back(line);
            }
            if (end == std::string_view::npos) {
                break;
            }
            start = end + 1;
        }
        return out;
    }

    std::vector<std::string> split_commas(std::string_view s) {
        std::vector<std::string> out;
        std::size_t              begin = 0;
        while (begin <= s.size()) {
            auto const end   = s.find(',', begin);
            auto const value = trim_view(s.substr(begin, (end == std::string_view::npos ? s.size() : end) - begin));
            if (!value.empty()) {
                out.emplace_back(value);
            }
            if (end == std::string_view::npos) {
                break;
            }
            begin = end + 1;
        }
        return out;
    }

    std::vector<std::string> words(std::string_view s) {
        std::vector<std::string> out;
        std::size_t              i = 0;
        while (i < s.size()) {
            while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) {
                ++i;
            }
            std::size_t const begin = i;
            while (i < s.size() && s[i] != ' ' && s[i] != '\t') {
                ++i;
            }
            if (i > begin) {
                out.emplace_back(s.substr(begin, i - begin));
            }
        }
        return out;
    }

    std::string first_n_lines(std::string_view s, std::size_t n) {
        if (n == 0) {
            return std::string(s);
        }
        std::string out;
        std::size_t start = 0;
        std::size_t seen  = 0;
        while (start < s.size() && seen < n) {
            auto const end  = s.find('\n', start);
            auto const stop = end == std::string_view::npos ? s.size() : end + 1;
            out.append(s.substr(start, stop - start));
            ++seen;
            start = stop;
        }
        if (!out.empty() && out.back() == '\n') {
            out.pop_back();
        }
        return out;
    }

    std::size_t to_size(std::string_view s, std::size_t fallback) {
        if (s.empty() || s.find_first_not_of("0123456789") != std::string_view::npos) {
            return fallback;
        }
        std::size_t value = 0;
        auto const  res   = std::from_chars(s.data(), s.data() + s.size(), value);
        if (res.ec != std::errc{} || res.ptr != s.data() + s.size()) {
            return fallback;
        }
        return value;
    }

    std::int64_t to_ll(std::string_view s, std::int64_t fallback) {
        if (s.empty()) {
            return fallback;
        }
        bool const             negative = s.front() == '-';
        std::string_view const digits   = negative ? s.substr(1) : s;
        if (digits.find_first_not_of("0123456789") != std::string_view::npos) {
            return fallback;
        }
        std::int64_t value = 0;
        auto const   res   = std::from_chars(digits.data(), digits.data() + digits.size(), value);
        if (res.ec != std::errc{} || res.ptr != digits.data() + digits.size()) {
            return fallback;
        }
        return negative ? -value : value;
    }

    std::string regex_escape(std::string_view s) {
        static constexpr char const* meta = "\\^$.|?*+()[]{}";
        std::string                  out;
        out.reserve(s.size() + 8);
        for (char const c : s) {
            for (char const* m = meta; *m != '\0'; ++m) {
                if (c == *m) {
                    out += '\\';
                    break;
                }
            }
            out += c;
        }
        return out;
    }

    std::string_view strip_trailing_newlines_view(std::string_view text) {
        while (!text.empty() && text.back() == '\n') {
            text.remove_suffix(1);
        }
        return text;
    }

    std::string strip_trailing_newlines(std::string_view text) {
        return std::string(strip_trailing_newlines_view(text));
    }

    std::string join(string_views parts, std::string_view separator) {
        std::string out;
        for (std::size_t i = 0; i < parts.size(); ++i) {
            if (i != 0) {
                out += separator;
            }
            out += parts[static_cast<std::ptrdiff_t>(i)];
        }
        return out;
    }

    std::string join_lines(string_views lines) {
        std::string out;
        for (auto const& line : lines) {
            out += line;
            out += '\n';
        }
        return out;
    }

    // Trim a --head-capped context the way `sed -n 1,Np` does: a range whose end
    // precedes its start counts as line 1, so a --head of 0 keeps one line while an
    // absent --head adds a single trailing newline.
    std::string trim_head(std::string_view const text, std::optional<std::size_t> const head_lines) {
        return trim_context_nl(text, head_lines);
    }

    bool is_all_digits(std::string_view text) {
        if (text.empty()) {
            return false;
        }
        return std::ranges::all_of(text, [](char c) {
            return c >= '0' && c <= '9';
        });
    }

    // Leading-zero tokens would be read in base 8 by an arithmetic test, where
    // 08-style tokens error out and count as false, so only all-zero values fail.
    bool is_positive_int_token(std::string_view const text) {
        if (!is_all_digits(text)) {
            return false;
        }
        return std::ranges::any_of(text, [](char c) {
            return c != '0';
        });
    }

    std::size_t parse_head_value(std::string_view const text) {
        std::string const copy(text);
        std::uint64_t     parsed = std::strtoull(copy.c_str(), nullptr, 10);
        parsed                   = std::min<std::size_t>(parsed, 0x7fff'ffff'ffff'ffffULL);
        return parsed;
    }

    bool ends_with(std::string_view text, std::string_view suffix) {
        return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
    }

    namespace {
        // The run of fence characters at the start of `line` (after indentation),
        // or 0 when the line is not a fence. `rest` is the text after the run.
        std::size_t fence_run(std::string_view line, char& marker, std::string_view& rest) {
            while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
                line.remove_prefix(1);
            }
            if (line.size() < 3 || (line.front() != '`' && line.front() != '~')) {
                return 0;
            }
            marker          = line.front();
            std::size_t run = 0;
            while (run < line.size() && line.substr(run).front() == marker) {
                ++run;
            }
            rest = line.substr(run);
            return run >= 3 ? run : 0;
        }

        bool is_blank(std::string_view line) {
            return std::ranges::all_of(line, [](char byte) {
                return byte == ' ' || byte == '\t' || byte == '\r';
            });
        }

        // Trim every edge whitespace, including newlines: a fenced payload ends
        // with the newline before the closing fence, which is not message content.
        std::string trim_whitespace(std::string_view text) {
            auto const space = [](char byte) {
                return byte == ' ' || byte == '\t' || byte == '\r' || byte == '\n' || byte == '\f' || byte == '\v';
            };
            while (!text.empty() && space(text.front())) {
                text.remove_prefix(1);
            }
            while (!text.empty() && space(text.back())) {
                text.remove_suffix(1);
            }
            return std::string(text);
        }
    } // namespace

    std::string extract_fenced_block(std::string_view const text) {
        std::size_t pos = 0;
        while (pos <= text.size()) {
            auto const             eol = text.find('\n', pos);
            std::string_view const line =
              text.substr(pos, eol == std::string_view::npos ? std::string_view::npos : eol - pos);

            char              marker = 0;
            std::string_view  rest;
            std::size_t const run = fence_run(line, marker, rest);
            if (run != 0) {
                // A closing line may only hold the same marker run (plus padding).
                std::size_t const body_start = eol == std::string_view::npos ? text.size() : eol + 1;
                std::size_t       scan       = body_start;
                while (scan <= text.size()) {
                    auto const             close_eol = text.find('\n', scan);
                    std::string_view const close_line =
                      text.substr(scan,
                                  close_eol == std::string_view::npos ? std::string_view::npos : close_eol - scan);

                    char              close_marker = 0;
                    std::string_view  close_rest;
                    std::size_t const close_run = fence_run(close_line, close_marker, close_rest);
                    if (close_run >= run && close_marker == marker && is_blank(close_rest)) {
                        return trim_whitespace(text.substr(body_start, scan - body_start));
                    }
                    if (close_eol == std::string_view::npos) {
                        break;
                    }
                    scan = close_eol + 1;
                }
                // Unterminated fence: the rest of the answer is the payload.
                return trim_whitespace(text.substr(body_start));
            }

            if (eol == std::string_view::npos) {
                break;
            }
            pos = eol + 1;
        }
        return trim_whitespace(text);
    }

    // Generalized helper for appending fenced code/text blocks efficiently
    void append_fenced(std::string&               out,
                       std::string_view           payload,
                       std::optional<std::size_t> head_lines,
                       std::string_view const     language) {
        std::string const trimmed = head_lines.has_value() ? trim_head(payload, head_lines) : std::string(payload);

        // out.reserve(out.size() + 3 + language.size() + 1 + trimmed.size() + 5);
        out.append("\n```");
        out.append(language);
        out.append("\n");
        out.append(trimmed);
        out.append("\n```\n");
    }

} // namespace dana::text
