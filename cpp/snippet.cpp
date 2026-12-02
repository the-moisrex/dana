#include "snippet.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef PROMPT_HAVE_LIBCLANG
#    include <clang-c/Index.h>
#endif

namespace dana::cpp_core {

    namespace {

        [[nodiscard]] bool is_space(char const c) {
            return std::isspace(static_cast<unsigned char>(c)) != 0;
        }

        [[nodiscard]] bool is_word(char const c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                   static_cast<unsigned char>(c) >= 128;
        }

        [[nodiscard]] std::string_view trim(std::string_view text) {
            auto const first = text.find_first_not_of(" \t\r");
            if (first == std::string_view::npos) {
                return {};
            }
            auto const last = text.find_last_not_of(" \t\r");
            return text.substr(first, last - first + 1);
        }

        [[nodiscard]] std::string lower_ascii(std::string_view text) {
            std::string out(text);
            for (char& c : out) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return out;
        }

        [[nodiscard]] std::vector<std::string_view> split_lines(std::string_view text) {
            std::vector<std::string_view> lines;
            std::size_t                   pos = 0;
            while (pos < text.size()) {
                auto const nl   = text.find('\n', pos);
                auto const end  = nl == std::string_view::npos ? text.size() : nl;
                auto       line = text.substr(pos, end - pos);
                if (!line.empty() && line.back() == '\r') {
                    line.remove_suffix(1);
                }
                lines.push_back(line);
                if (nl == std::string_view::npos) {
                    break;
                }
                pos = nl + 1;
            }
            return lines;
        }

        struct [[nodiscard]] fence_info {
            char             marker = '\0';
            std::size_t      width  = 0;
            std::string_view info;
        };

        [[nodiscard]] std::optional<fence_info> parse_fence(std::string_view line) {
            auto const indent = line.find_first_not_of(' ');
            if (indent == std::string_view::npos || indent > 3) {
                return std::nullopt;
            }
            line.remove_prefix(indent);
            if (line.empty() || (line.front() != '`' && line.front() != '~')) {
                return std::nullopt;
            }

            auto const  marker = line.front();
            std::size_t width  = 0;
            while (width < line.size() && line[width] == marker) {
                ++width;
            }
            if (width < 3) {
                return std::nullopt;
            }
            auto const info = trim(line.substr(width));
            if (marker == '`' && info.find('`') != std::string_view::npos) {
                return std::nullopt;
            }
            return fence_info{.marker = marker, .width = width, .info = info};
        }

        [[nodiscard]] bool is_closing_fence(std::string_view line, char marker, std::size_t width) {
            auto const indent = line.find_first_not_of(' ');
            if (indent == std::string_view::npos || indent > 3) {
                return false;
            }
            line.remove_prefix(indent);
            std::size_t count = 0;
            while (count < line.size() && line[count] == marker) {
                ++count;
            }
            return count >= width && trim(line.substr(count)).empty();
        }

        [[nodiscard]] std::string info_lang(std::string_view info) {
            auto const first = info.find_first_of(" \t");
            auto       word  = info.substr(0, first == std::string_view::npos ? info.size() : first);
            if (word.starts_with("{")) {
                word.remove_prefix(1);
            }
            if (word.ends_with("}")) {
                word.remove_suffix(1);
            }
            if (word.starts_with(".")) {
                word.remove_prefix(1);
            }
            return lower_ascii(word);
        }

        [[nodiscard]] bool is_cpp_lang(std::string_view lang) {
            return lang == "cpp" || lang == "c++" || lang == "cxx" || lang == "cc" || lang == "c" || lang == "h" ||
                   lang == "hpp" || lang == "hh" || lang == "hxx" || lang == "ixx" || lang == "objc++" ||
                   lang == "objective-c++";
        }

        [[nodiscard]] bool all_digits(std::string_view text) {
            return !text.empty() && std::ranges::all_of(text, [](char const c) {
                return c >= '0' && c <= '9';
            });
        }

        struct [[nodiscard]] file_header {
            std::string label;
            std::size_t line = 0;
        };

        [[nodiscard]] file_header parse_file_header(std::string_view line) {
            line = trim(line);
            if (!line.starts_with("File:")) {
                return {};
            }
            auto       rest  = trim(line.substr(5));
            auto const colon = rest.rfind(':');
            if (colon != std::string_view::npos && all_digits(rest.substr(colon + 1))) {
                std::size_t number = 0;
                for (char const c : rest.substr(colon + 1)) {
                    number = number * 10 + static_cast<std::size_t>(c - '0');
                }
                return file_header{.label = std::string(rest.substr(0, colon)), .line = number};
            }
            return file_header{.label = std::string(rest)};
        }

        [[nodiscard]] bool strip_line_prefix(std::string_view line, std::string_view& rest, std::size_t& number) {
            std::size_t i = 0;
            while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) {
                ++i;
            }
            auto const start = i;
            while (i < line.size() && line[i] >= '0' && line[i] <= '9') {
                ++i;
            }
            if (i == start || i >= line.size() || line[i] != ':') {
                return false;
            }

            number = 0;
            for (auto k = start; k < i; ++k) {
                number = number * 10 + static_cast<std::size_t>(line[k] - '0');
            }
            ++i;
            if (i < line.size() && line[i] == ' ') {
                ++i;
            }
            rest = line.substr(i);
            return true;
        }

        [[nodiscard]] snippet_block make_block(
          std::vector<std::string_view> const& lines,
          std::size_t                          begin,
          std::size_t                          end,
          file_header const&                   header) {
            snippet_block block;
            block.label = header.label;

            bool                          all_numbered = true;
            std::size_t                   first_number = 0;
            std::vector<std::string_view> stripped;
            stripped.reserve(end - begin);

            for (std::size_t i = begin; i < end; ++i) {
                std::string_view rest;
                std::size_t      number = 0;
                if (strip_line_prefix(lines[i], rest, number)) {
                    if (first_number == 0) {
                        first_number = number;
                    }
                    stripped.push_back(rest);
                } else {
                    if (!trim(lines[i]).empty()) {
                        all_numbered = false;
                    }
                    stripped.push_back(lines[i]);
                }
            }

            auto const use_stripped = all_numbered && first_number != 0;
            block.first_line        = use_stripped ? first_number : (header.line == 0 ? 1 : header.line);

            block.code.reserve((end - begin) * 32);
            if (use_stripped) {
                for (auto const line : stripped) {
                    block.code.append(line);
                    block.code.push_back('\n');
                }
            } else {
                for (std::size_t i = begin; i < end; ++i) {
                    block.code.append(lines[i]);
                    block.code.push_back('\n');
                }
            }
            return block;
        }

        [[nodiscard]] std::vector<snippet_block> whole_text_block(std::string_view text) {
            auto lines = split_lines(text);
            if (lines.empty()) {
                return {};
            }

            bool        all_numbered = true;
            std::size_t first_number = 0;
            for (auto const line : lines) {
                std::string_view rest;
                std::size_t      number = 0;
                if (strip_line_prefix(line, rest, number)) {
                    if (first_number == 0) {
                        first_number = number;
                    }
                } else if (!trim(line).empty()) {
                    all_numbered = false;
                }
            }

            snippet_block block;
            block.first_line = all_numbered && first_number != 0 ? first_number : 1;
            block.code.reserve(text.size() + 1);
            for (auto const line : lines) {
                std::string_view rest;
                std::size_t      number = 0;
                if (all_numbered && first_number != 0 && strip_line_prefix(line, rest, number)) {
                    block.code.append(rest);
                } else {
                    block.code.append(line);
                }
                block.code.push_back('\n');
            }
            return {std::move(block)};
        }

#ifdef PROMPT_HAVE_LIBCLANG

        [[nodiscard]] std::vector<token> tokenize_libclang(std::string_view snippet) {
            if (snippet.empty()) {
                return {};
            }
            if (snippet.size() >= std::numeric_limits<unsigned>::max()) {
                throw std::runtime_error("snippet too large for Clang source locations");
            }

            std::unique_ptr<void, decltype(&clang_disposeIndex)> index(clang_createIndex(0, 0), clang_disposeIndex);
            if (!index) {
                throw std::runtime_error("cannot initialize libclang");
            }

            constexpr char name[] = "cpp-core-snippet.cpp";
            CXUnsavedFile  input{name, snippet.data(), static_cast<unsigned long>(snippet.size())};
            char const*    args[] = {"-x", "c++", "-std=c++2c", "-nostdinc", "-nostdinc++"};

            CXTranslationUnit raw    = nullptr;
            auto const        status = clang_parseTranslationUnit2(
              index.get(),
              name,
              args,
              5,
              &input,
              1,
              CXTranslationUnit_KeepGoing | CXTranslationUnit_DetailedPreprocessingRecord,
              &raw);
            std::unique_ptr<CXTranslationUnitImpl, decltype(&clang_disposeTranslationUnit)> unit(
              raw,
              clang_disposeTranslationUnit);
            if (status != CXError_Success || !unit) {
                throw std::runtime_error("libclang could not parse the snippet");
            }

            auto file = clang_getFile(unit.get(), name);
            if (file == nullptr) {
                throw std::runtime_error("libclang could not locate the snippet buffer");
            }
            auto const range =
              clang_getRange(clang_getLocationForOffset(unit.get(), file, 0),
                             clang_getLocationForOffset(unit.get(), file, static_cast<unsigned>(snippet.size())));

            struct token_buffer {
                CXTranslationUnit unit   = nullptr;
                CXToken*          tokens = nullptr;
                unsigned          count  = 0;

                ~token_buffer() {
                    if (tokens != nullptr) {
                        clang_disposeTokens(unit, tokens, count);
                    }
                }
            } buffer{unit.get()};

            clang_tokenize(unit.get(), range, &buffer.tokens, &buffer.count);

            std::unique_ptr<CXSourceRangeList, decltype(&clang_disposeSourceRangeList)> skipped(
              clang_getSkippedRanges(unit.get(), file),
              clang_disposeSourceRangeList);
            std::vector<std::pair<unsigned, unsigned>> inactive;
            if (skipped) {
                for (unsigned i = 0; i < skipped->count; ++i) {
                    unsigned begin = 0;
                    unsigned end   = 0;
                    clang_getSpellingLocation(
                      clang_getRangeStart(skipped->ranges[i]),
                      nullptr,
                      nullptr,
                      nullptr,
                      &begin);
                    clang_getSpellingLocation(clang_getRangeEnd(skipped->ranges[i]), nullptr, nullptr, nullptr, &end);
                    inactive.emplace_back(begin, end);
                }
            }
            std::ranges::sort(inactive);
            auto skip = inactive.begin();

            std::vector<token> result;
            result.reserve(buffer.count);
            for (unsigned i = 0; i < buffer.count; ++i) {
                auto const kind = clang_getTokenKind(buffer.tokens[i]);
                if (kind == CXToken_Comment) {
                    continue;
                }

                unsigned line   = 0;
                unsigned offset = 0;
                clang_getSpellingLocation(
                  clang_getTokenLocation(unit.get(), buffer.tokens[i]),
                  nullptr,
                  &line,
                  nullptr,
                  &offset);

                while (skip != inactive.end() && skip->second <= offset) {
                    ++skip;
                }
                if (skip != inactive.end() && skip->first <= offset) {
                    continue;
                }

                std::string spelling;
                if (kind != CXToken_Literal) {
                    struct spelling_holder {
                        CXString value;

                        ~spelling_holder() {
                            clang_disposeString(value);
                        }
                    } holder{clang_getTokenSpelling(unit.get(), buffer.tokens[i])};

                    if (auto const* text = clang_getCString(holder.value)) {
                        spelling = text;
                    }
                }
                result.push_back({.text = std::move(spelling), .line = line});
            }
            return result;
        }

#endif

        [[nodiscard]] std::vector<token> tokenize_fallback(std::string_view snippet) {
            std::vector<token> result;
            std::size_t        line = 1;

            for (std::size_t i = 0; i < snippet.size();) {
                auto const start = i;
                auto const first = line;
                auto       take  = [&] {
                    if (snippet[i] == '\n') {
                        ++line;
                    }
                    ++i;
                };

                auto const rest = snippet.substr(i);
                if (rest.starts_with("//")) {
                    while (i < snippet.size() && snippet[i] != '\n') {
                        if (snippet.substr(i).starts_with("\\\r\n")) {
                            take();
                            take();
                            take();
                        } else if (snippet.substr(i).starts_with("\\\n")) {
                            take();
                            take();
                        } else {
                            take();
                        }
                    }
                    continue;
                }
                if (rest.starts_with("/*")) {
                    auto end = snippet.find("*/", i + 2);
                    end      = end == std::string_view::npos ? snippet.size() : end + 2;
                    while (i < end) {
                        take();
                    }
                    continue;
                }
                if (is_space(snippet[i])) {
                    take();
                    continue;
                }

                if (is_word(snippet[i])) {
                    bool const numeric = snippet[i] >= '0' && snippet[i] <= '9';
                    do {
                        take();
                    } while (i < snippet.size() &&
                             (is_word(snippet[i]) ||
                              (numeric && snippet[i] == '\'' && i + 1 < snippet.size() && is_word(snippet[i + 1]))));

                    auto const word = snippet.substr(start, i - start);
                    if ((word == "R" || word == "u8R" || word == "LR" || word == "uR" || word == "UR") &&
                        i < snippet.size() && snippet[i] == '"')
                    {
                        auto const open = snippet.find('(', i + 1);
                        if (open != std::string_view::npos && open - i - 1 <= 16) {
                            auto const stop = ")" + std::string(snippet.substr(i + 1, open - i - 1)) + "\"";
                            auto       end  = snippet.find(stop, open + 1);
                            end             = end == std::string_view::npos ? snippet.size() : end + stop.size();
                            while (i < end) {
                                take();
                            }
                            result.push_back({.text = {}, .line = first});
                            continue;
                        }
                    }
                    result.push_back({.text = std::string(word), .line = first});
                    continue;
                }

                if (snippet[i] == '\'' || snippet[i] == '"') {
                    auto const quote = snippet[i];
                    take();
                    while (i < snippet.size()) {
                        auto const c = snippet[i];
                        take();
                        if (c == quote) {
                            break;
                        }
                        if (c == '\\' && i < snippet.size()) {
                            take();
                        }
                    }
                    result.push_back({.text = {}, .line = first});
                    continue;
                }

                take();
                result.push_back({.text = std::string(snippet.substr(start, i - start)), .line = first});
            }
            return result;
        }

    } // namespace

    std::vector<snippet_block> extract_cpp_blocks(std::string_view text) {
        auto lines = split_lines(text);
        if (lines.empty()) {
            return {};
        }

        struct [[nodiscard]] pending_block {
            std::size_t open  = 0;
            std::size_t begin = 0;
            std::size_t end   = 0;
            std::string lang;
        };

        std::vector<pending_block> blocks;
        for (std::size_t i = 0; i < lines.size();) {
            auto const fence = parse_fence(lines[i]);
            if (!fence) {
                ++i;
                continue;
            }

            std::size_t j = i + 1;
            while (j < lines.size() && !is_closing_fence(lines[j], fence->marker, fence->width)) {
                ++j;
            }
            blocks.push_back({.open = i, .begin = i + 1, .end = j, .lang = info_lang(fence->info)});
            i = j < lines.size() ? j + 1 : lines.size();
        }

        if (blocks.empty()) {
            return whole_text_block(text);
        }

        std::vector<pending_block> chosen;
        for (auto const& block : blocks) {
            if (is_cpp_lang(block.lang)) {
                chosen.push_back(block);
            }
        }
        if (chosen.empty()) {
            for (auto const& block : blocks) {
                if (block.lang.empty()) {
                    chosen.push_back(block);
                }
            }
        }
        if (chosen.empty()) {
            return {};
        }

        std::vector<snippet_block> result;
        result.reserve(chosen.size());
        for (auto const& block : chosen) {
            file_header header;
            for (std::size_t back = 1; back <= 3 && back <= block.open; ++back) {
                auto const candidate = parse_file_header(lines[block.open - back]);
                if (!candidate.label.empty()) {
                    header = candidate;
                    break;
                }
            }
            result.push_back(make_block(lines, block.begin, block.end, header));
        }
        return result;
    }

    std::vector<token> tokenize(std::string_view code) {
#ifdef PROMPT_HAVE_LIBCLANG
        try {
            return tokenize_libclang(code);
        } catch (...) {
            // A malformed/unusual snippet must not fail the prompt; the scanner
            // still ignores comments and literals.
        }
#endif
        return tokenize_fallback(code);
    }

} // namespace dana::cpp_core
