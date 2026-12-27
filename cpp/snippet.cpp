#include "snippet.hpp"

#include "core/strings.hpp"

#include <algorithm>
#include <array>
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
        using text::is_space;
        using text::lower;
        using text::trim_view;

        [[nodiscard]] bool is_word(char const c) noexcept {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                   static_cast<std::uint8_t>(c) >= 128;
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

        // todo: add docstring; I don't even know what fence is here
        [[nodiscard]] std::optional<fence_info> parse_fence(std::string_view line) {
            auto const indent = line.find_first_not_of(' ');
            if (indent > 3) {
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
            auto const info = trim_view(line.substr(width));
            if (marker == '`' && info.contains('`')) {
                return std::nullopt;
            }
            return fence_info{.marker = marker, .width = width, .info = info};
        }

        // todo: add docstring
        [[nodiscard]] bool is_closing_fence(std::string_view line, char marker, std::size_t width) {
            auto const indent = line.find_first_not_of(' ');
            if (indent > 3) {
                return false;
            }
            line.remove_prefix(indent);
            std::size_t count = 0;
            while (count < line.size() && line[count] == marker) {
                ++count;
            }
            return count >= width && trim_view(line.substr(count)).empty();
        }

        // todo: add docstring
        [[nodiscard]] std::string info_lang(std::string_view info) {
            auto const first = info.find_first_of(" \t");
            auto       word  = info.substr(0, first == std::string_view::npos ? info.size() : first);
            if (word.starts_with('{')) {
                word.remove_prefix(1);
            }
            if (word.ends_with('}')) {
                word.remove_suffix(1);
            }
            if (word.starts_with('.')) {
                word.remove_prefix(1);
            }
            return lower(word);
        }

        // todo: make this general function, I even believe this code is duplicated!
        [[nodiscard]] bool is_cpp_lang(std::string_view const lang) noexcept {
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
            line = trim_view(line);
            if (line.starts_with("<file ")) {
                auto const attr = [&](std::string_view key) -> std::string_view {
                    std::string const needle = std::string(key) + "=\"";
                    auto const        at     = line.find(needle);
                    if (at == std::string_view::npos) {
                        return {};
                    }
                    auto const begin = at + needle.size();
                    auto const end   = line.find('"', begin);
                    if (end == std::string_view::npos) {
                        return {};
                    }
                    return line.substr(begin, end - begin);
                };
                auto const name = attr("name");
                if (name.empty()) {
                    return {};
                }
                std::string label     = std::string(name);
                std::size_t number    = 0;
                bool        have_line = false;
                auto const  line_attr = attr("line");
                if (!line_attr.empty() && all_digits(line_attr)) {
                    for (char const c : line_attr) {
                        number = number * 10 + static_cast<std::size_t>(c - '0');
                    }
                    have_line = true;
                }
                auto const colon = name.rfind(':');
                if (colon != std::string_view::npos && all_digits(name.substr(colon + 1))) {
                    label = std::string(name.substr(0, colon));
                    if (!have_line) {
                        for (char const c : name.substr(colon + 1)) {
                            number = number * 10 + static_cast<std::size_t>(c - '0');
                        }
                    }
                }
                return file_header{.label = std::move(label), .line = number};
            }
            if (!line.starts_with("File:")) {
                return {};
            }
            auto const rest  = trim_view(line.substr(5));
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

        [[nodiscard]] bool strip_line_prefix(std::string_view const line, std::string_view& rest, std::size_t& number) {
            std::size_t i = 0;
            while (i < line.size() && (line.at(i) == ' ' || line.at(i) == '\t')) {
                ++i;
            }
            auto const start = i;
            while (i < line.size() && line.at(i) >= '0' && line.at(i) <= '9') {
                ++i;
            }
            if (i == start || i >= line.size() || line.at(i) != ':') {
                return false;
            }

            number = 0;
            for (auto k = start; k < i; ++k) {
                number = number * 10 + static_cast<std::size_t>(line[k] - '0');
            }
            ++i;
            if (i < line.size() && line.at(i) == ' ') {
                ++i;
            }
            rest = line.substr(i);
            return true;
        }

        [[nodiscard]] snippet_block make_block(
          std::vector<std::string_view> const& lines,
          std::size_t const                    begin,
          std::size_t const                    end,
          file_header const&                   header) {
            snippet_block block;
            block.label = header.label;

            bool                          all_numbered = true;
            std::size_t                   first_number = 0;
            std::vector<std::string_view> stripped;
            stripped.reserve(end - begin);

            // Define a subrange view for the requested slice of lines
            auto const selected = std::ranges::subrange(lines.begin() + static_cast<std::ptrdiff_t>(begin),
                                                        lines.begin() + static_cast<std::ptrdiff_t>(end));

            // Replace first index-based loop with a range-for loop (ES.71)
            for (auto const line : selected) {
                std::string_view rest;
                std::size_t      number = 0;

                if (strip_line_prefix(line, rest, number)) {
                    if (first_number == 0) {
                        first_number = number;
                    }
                    stripped.push_back(rest);
                } else {
                    if (!trim_view(line).empty()) {
                        all_numbered = false;
                    }
                    stripped.push_back(line);
                }
            }

            auto const use_stripped = all_numbered && first_number != 0;
            if (use_stripped) {
                block.first_line = first_number;
            } else {
                block.first_line = header.line == 0 ? 1 : header.line;
            }

            block.code.reserve((end - begin) * 32);
            if (use_stripped) {
                for (auto const line : stripped) {
                    block.code.append(line);
                    block.code.push_back('\n');
                }
            } else {
                for (auto const line : selected) {
                    block.code.append(line);
                    block.code.push_back('\n');
                }
            }

            return block;
        }

        // todo: Make this a general function, I even think we have almost the same thing implemented in `extract/langs`
        [[nodiscard]] bool looks_like_cpp(std::string_view const text) noexcept {
            // Chain context is often prose (a symbol header, a note, an AI
            // answer). Treating all of it as code produces nonsense hits, so the
            // whole-text fallback only applies when the text has code markers.
            return text.contains(';') || text.contains('{') || text.contains('}') || text.contains("#include") ||
                   text.contains("#define") || text.contains("//") || text.contains("/*");
        }

        [[nodiscard]] std::vector<snippet_block> whole_text_block(std::string_view text) {
            auto const lines = split_lines(text);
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
                } else if (!trim_view(line).empty()) {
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

            std::unique_ptr<void, decltype(&clang_disposeIndex)> const index(
              clang_createIndex(0, 0),
              clang_disposeIndex);
            if (!index) {
                throw std::runtime_error("cannot initialize libclang");
            }

            constexpr char const* name = "cpp-core-snippet.cpp";
            CXUnsavedFile         input{
              .Filename = name,
              .Contents = snippet.data(),
              .Length   = static_cast<unsigned long>(snippet.size()),
            };
            std::array<char const*, 5> const args = {
              "-x",
              "c++",
              "-std=c++2c",
              "-nostdinc",
              "-nostdinc++",
            };

            CXTranslationUnit raw    = nullptr;
            auto const        status = clang_parseTranslationUnit2(
              index.get(),
              name,
              args.data(),
              static_cast<unsigned>(args.size()),
              &input,
              1,
              CXTranslationUnit_KeepGoing | CXTranslationUnit_DetailedPreprocessingRecord,
              &raw);
            std::unique_ptr<CXTranslationUnitImpl, decltype(&clang_disposeTranslationUnit)> const unit(
              raw,
              clang_disposeTranslationUnit);
            if (status != CXError_Success || !unit) {
                throw std::runtime_error("libclang could not parse the snippet");
            }

            auto* file = clang_getFile(unit.get(), name);
            if (file == nullptr) {
                throw std::runtime_error("libclang could not locate the snippet buffer");
            }
            auto const range =
              clang_getRange(clang_getLocationForOffset(unit.get(), file, 0),
                             clang_getLocationForOffset(unit.get(), file, static_cast<unsigned>(snippet.size())));

            struct token_buffer {
                explicit token_buffer(CXTranslationUnit translation_unit) : unit(translation_unit) {}

                token_buffer(token_buffer const&)            = delete;
                token_buffer(token_buffer&&)                 = delete;
                token_buffer& operator=(token_buffer const&) = delete;
                token_buffer& operator=(token_buffer&&)      = delete;

                ~token_buffer() {
                    if (tokens != nullptr) {
                        clang_disposeTokens(unit, tokens, count);
                    }
                }

                // todo: make these private
                CXTranslationUnit unit   = nullptr;
                CXToken*          tokens = nullptr;
                unsigned          count  = 0;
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
                {
                    struct spelling_holder {
                        explicit spelling_holder(CXString spelling) : value(spelling) {}

                        spelling_holder(spelling_holder const&)            = delete;
                        spelling_holder(spelling_holder&&)                 = delete;
                        spelling_holder& operator=(spelling_holder const&) = delete;
                        spelling_holder& operator=(spelling_holder&&)      = delete;

                        ~spelling_holder() {
                            clang_disposeString(value);
                        }

                        CXString value;
                    };

                    spelling_holder const holder{clang_getTokenSpelling(unit.get(), buffer.tokens[i])};

                    if (auto const* text = clang_getCString(holder.value)) {
                        spelling = text;
                    }
                }
                if (kind == CXToken_Literal) {
                    // Keep numeric literals (the magic-constant detector needs
                    // them) but blank strings and character literals so a token
                    // pattern cannot accidentally span one.
                    bool const numeric =
                      !spelling.empty() &&
                      ((spelling.front() >= '0' && spelling.front() <= '9') ||
                       (spelling.front() == '.' && spelling.size() > 1 && spelling[1] >= '0' && spelling[1] <= '9'));
                    if (!numeric) {
                        spelling.clear();
                    }
                }
                result.push_back({.text = std::move(spelling), .line = line});
            }
            return result;
        }

#endif

        [[nodiscard]] std::optional<bool> parse_if_condition(std::string_view argument) {
            auto const comment = argument.find("//");
            if (comment != std::string_view::npos) {
                argument = argument.substr(0, comment);
            }
            argument = trim_view(argument);
            if (argument.empty()) {
                return std::nullopt;
            }
            if (argument == "true") {
                return true;
            }
            if (argument == "false") {
                return false;
            }
            if (std::ranges::all_of(argument,
                                    [](char const c) {
                                        return c >= '0' && c <= '9';
                                    }))
            {
                return argument != "0";
            }
            return std::nullopt;
        }

        // Blank out lines inside an inactive `#if 0` region while keeping the
        // line count intact, so fallback token line numbers still point at the
        // original source. Unknown conditions (macros, `defined`, `__cplusplus`)
        // are treated as active because they cannot be evaluated here.
        [[nodiscard]] std::string filter_inactive_preprocessor(std::string_view snippet) {
            struct [[nodiscard]] frame {
                bool parent_active = true;
                bool active        = true;
                bool taken         = true;
                bool known         = false;
            };

            std::vector<frame> stack;
            bool               active = true;
            std::string        out;
            out.reserve(snippet.size());

            for (std::size_t pos = 0; pos < snippet.size();) {
                auto const nl   = snippet.find('\n', pos);
                auto const end  = nl == std::string_view::npos ? snippet.size() : nl;
                auto const line = snippet.substr(pos, end - pos);

                auto directive = trim_view(line);
                if (!directive.empty() && directive.front() == '#') {
                    directive.remove_prefix(1);
                    directive = trim_view(directive);

                    auto const split = directive.find_first_of(" \t");
                    auto const word  = directive.substr(0, split);
                    auto const rest =
                      split == std::string_view::npos ? std::string_view{} : trim_view(directive.substr(split));

                    if (word == "if") {
                        auto const condition = parse_if_condition(rest);
                        frame      next;
                        next.parent_active = active;
                        next.known         = condition.has_value();
                        next.active        = active && condition.value_or(true);
                        // An unknown condition may or may not be taken; leaving
                        // `taken` false keeps a later `#else`/`#elif` active.
                        next.taken         = next.known && next.active;
                        stack.push_back(next);
                        active = next.active;
                    } else if (word == "ifdef" || word == "ifndef") {
                        stack.push_back({.parent_active = active, .active = active, .taken = false, .known = false});
                        active = stack.back().active;
                    } else if (word == "elif") {
                        if (!stack.empty()) {
                            auto&      top       = stack.back();
                            auto const condition = parse_if_condition(rest);
                            if (condition.has_value()) {
                                top.active = top.parent_active && !top.taken && *condition;
                                top.taken  = top.taken || top.active;
                            } else {
                                // Unknown: the branch may be active, but it must
                                // not mark the chain as definitely taken.
                                top.active = top.parent_active && !top.taken;
                            }
                            active = top.active;
                        }
                    } else if (word == "else") {
                        if (!stack.empty()) {
                            auto& top  = stack.back();
                            top.active = top.parent_active && !top.taken;
                            top.taken  = true;
                            active     = top.active;
                        }
                    } else if ((word == "endif") && (!stack.empty())) {
                        active = stack.back().parent_active;
                        stack.pop_back();
                    }
                }

                if (active) {
                    out.append(line);
                } else {
                    out.append(line.size(), ' ');
                }
                if (nl != std::string_view::npos) {
                    out.push_back('\n');
                }
                pos = nl == std::string_view::npos ? snippet.size() : nl + 1;
            }
            return out;
        }

        [[nodiscard]] std::vector<token> tokenize_fallback_impl(std::string_view snippet) {
            std::vector<token> result;
            std::size_t        line = 1;

            for (std::size_t i = 0; i < snippet.size();) {
                auto const start = i;
                auto const first = line;
                auto const take  = [&] {
                    if (snippet.at(i) == '\n') {
                        ++line;
                    }
                    ++i;
                };

                auto const rest = snippet.substr(i);
                if (rest.starts_with("//")) {
                    while (i < snippet.size() && snippet.at(i) != '\n') {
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
                if (is_space(snippet.at(i))) {
                    take();
                    continue;
                }

                if (is_word(snippet.at(i))) {
                    bool const numeric = snippet.at(i) >= '0' && snippet.at(i) <= '9';
                    take();
                    while (i < snippet.size() &&
                           (is_word(snippet.at(i)) ||
                            (numeric && snippet.at(i) == '\'' && i + 1 < snippet.size() && is_word(snippet[i + 1]))))
                    {
                        take();
                    }

                    auto const word = snippet.substr(start, i - start);
                    if ((word == "R" || word == "u8R" || word == "LR" || word == "uR" || word == "UR") &&
                        i < snippet.size() && snippet.at(i) == '"')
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

                if (snippet.at(i) == '\'' || snippet.at(i) == '"') {
                    auto const quote = snippet.at(i);
                    take();
                    while (i < snippet.size()) {
                        auto const c = snippet.at(i);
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

    std::vector<token> tokenize_fallback(std::string_view code) {
        return tokenize_fallback_impl(filter_inactive_preprocessor(code));
    }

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
            auto const fence = parse_fence(lines.at(i));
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
            return looks_like_cpp(text) ? whole_text_block(text) : std::vector<snippet_block>{};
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
            return tokenize_fallback(code);
        }
#else
        return tokenize_fallback(code);
#endif
    }

} // namespace dana::cpp_core
