#include "analysis.hpp"

#include "ast.hpp"
#include "patterns.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <cstdint>

namespace dana::cpp_core {

    namespace {

        [[nodiscard]] bool is_identifier(std::string_view text) {
            if (text.empty()) {
                return false;
            }
            auto const first = static_cast<std::uint8_t>(text.front());
            if (std::isalpha(first) == 0 && first != '_' && first < 128) {
                return false;
            }
            return std::ranges::all_of(text, [](char const c) {
                auto const value = static_cast<std::uint8_t>(c);
                return std::isalnum(value) != 0 || c == '_' || value >= 128;
            });
        }

        [[nodiscard]] bool is_punctuation(std::string_view text) {
            return std::ranges::none_of(text, [](char const c) {
                auto const value = static_cast<std::uint8_t>(c);
                return std::isalnum(value) != 0 || c == '_' || value >= 128;
            });
        }

        [[nodiscard]] bool is_numeric_literal(std::string_view text) {
            if (text.empty()) {
                return false;
            }
            if (text.front() >= '0' && text.front() <= '9') {
                return true;
            }
            return text.size() > 1 && text.front() == '.' && text[1] >= '0' && text[1] <= '9';
        }

        [[nodiscard]] bool is_small_constant(std::string_view text) {
            std::string literal;
            literal.reserve(text.size());
            for (char const c : text) {
                if (c != '\'') {
                    literal.push_back(c);
                }
            }
            if (literal.empty()) {
                return false;
            }

            std::size_t start = 0;
            unsigned    base  = 10;
            if (literal.size() > 2 && literal[0] == '0' && (literal[1] == 'x' || literal[1] == 'X')) {
                base  = 16;
                start = 2;
            } else if (literal.size() > 2 && literal[0] == '0' && (literal[1] == 'b' || literal[1] == 'B')) {
                base  = 2;
                start = 2;
            }

            auto const digit_value = [](char const c) -> unsigned {
                if (c >= '0' && c <= '9') {
                    return static_cast<unsigned>(c - '0');
                }
                if (c >= 'a' && c <= 'f') {
                    return static_cast<unsigned>(c - 'a' + 10);
                }
                if (c >= 'A' && c <= 'F') {
                    return static_cast<unsigned>(c - 'A' + 10);
                }
                return 16U;
            };

            std::size_t end = start;
            while (end < literal.size() && digit_value(literal[end]) < base) {
                ++end;
            }
            if (end == start && (base != 10 || literal.front() != '.')) {
                return false;
            }

            auto const rest              = std::string_view(literal).substr(end);
            auto const is_integer_suffix = [](std::string_view suffix) {
                return std::ranges::all_of(suffix, [](char const c) {
                    return c == 'u' || c == 'U' || c == 'l' || c == 'L' || c == 'z' || c == 'Z';
                });
            };

            if (rest.empty() || is_integer_suffix(rest)) {
                unsigned long long value = 0;
                for (std::size_t i = start; i < end; ++i) {
                    value = value * base + digit_value(literal[i]);
                    if (value > 2) {
                        return false;
                    }
                }
                return value <= 2;
            }

            // A `.`, `e`/`E`, or `p`/`P` starts a floating literal. Parse the
            // whole thing so `2.5`, `1e9`, and `0xFF` are not mistaken for the
            // small integer at their start.
            std::string_view number = literal;
            if (!number.empty() &&
                (number.back() == 'f' || number.back() == 'F' || number.back() == 'l' || number.back() == 'L'))
            {
                number.remove_suffix(1);
            }
            std::string const buffer(number);
            char*             parse_end = nullptr;
            auto const        value     = std::strtod(buffer.c_str(), &parse_end);
            return parse_end == buffer.c_str() + buffer.size() && value >= 0.0 && value <= 2.0;
        }

        [[nodiscard]] bool is_all_caps_identifier(std::string_view text) {
            bool has_alpha = false;
            for (char const c : text) {
                if (c >= 'a' && c <= 'z') {
                    return false;
                }
                if (c >= 'A' && c <= 'Z') {
                    has_alpha = true;
                } else if (c != '_' && (c < '0' || c > '9')) {
                    return false;
                }
            }
            return has_alpha && text.size() >= 3;
        }

        [[nodiscard]] bool is_broad_token(std::string_view text) {
            // A one-token pattern built from a common keyword or operator fires
            // on almost every snippet. Those rules are covered by the AST pass,
            // the title fallback, or `--exhaustive`; the default catalog stays
            // precise by ignoring them here.
            static constexpr auto kBroad = std::to_array<std::string_view>({
              "[",         "]",       "(",        ")",         "{",        "}",        "&",        "&&",
              "*",         "=",       "==",       "!",         "~",        "...",      "if",       "else",
              "for",       "while",   "do",       "switch",    "case",     "default",  "return",   "const",
              "constexpr", "static",  "inline",   "virtual",   "explicit", "mutable",  "volatile", "noexcept",
              "override",  "final",   "using",    "namespace", "template", "class",    "struct",   "enum",
              "union",     "typedef", "typename", "concept",   "requires", "throw",    "try",      "catch",
              "goto",      "break",   "continue", "new",       "delete",   "auto",     "void",     "int",
              "char",      "bool",    "long",     "short",     "float",    "double",   "unsigned", "signed",
              "size_t",    "0",       "1",        "2",         "operator", "function", "public",   "private",
              "protected", "this",    "nullptr",  "true",      "false",
            });
            return std::ranges::find(kBroad, text) != std::end(kBroad);
        }

        [[nodiscard]] bool pattern_is_broad(pattern const& candidate) {
#ifndef PROMPT_HAVE_LIBCLANG
            // Without the AST pass, the one-token `new`/`delete` patterns are
            // the only R.11 detectors, so they must not be filtered out.
            if (candidate.rule == "R.11") {
                return false;
            }
#endif
            std::size_t count = 0;
            for (auto const& token : candidate.tokens) {
                if (token.empty()) {
                    break;
                }
                ++count;
            }
            return count == 1 && is_broad_token(candidate.tokens[0]);
        }

        [[nodiscard]] bool
        matches_pattern(std::vector<token> const& tokens, std::size_t index, pattern const& candidate) {
            std::size_t offset = 0;
            for (; offset < candidate.tokens.size() && !candidate.tokens[offset].empty(); ++offset) {
                if (index + offset >= tokens.size() ||
                    std::string_view(tokens[index + offset].text) != candidate.tokens[offset])
                {
                    return false;
                }
            }
            return offset != 0;
        }

        [[nodiscard]] bool is_common_keyword(std::string_view word) {
            static constexpr auto kKeywords = std::to_array<std::string_view>({
              "auto",      "void",      "bool",          "char",         "long",     "short",     "float",
              "double",    "unsigned",  "signed",        "int",          "size_t",   "const",     "constexpr",
              "consteval", "constinit", "static",        "inline",       "virtual",  "explicit",  "mutable",
              "volatile",  "noexcept",  "override",      "final",        "using",    "namespace", "template",
              "class",     "struct",    "enum",          "union",        "typedef",  "typename",  "concept",
              "requires",  "throw",     "try",           "catch",        "goto",     "break",     "continue",
              "new",       "delete",    "return",        "if",           "else",     "for",       "while",
              "do",        "switch",    "case",          "default",      "public",   "private",   "protected",
              "this",      "nullptr",   "true",          "false",        "operator", "sizeof",    "decltype",
              "alignas",   "alignof",   "static_assert", "thread_local", "extern",   "register",  "friend",
              "function",
            });
            return std::ranges::find(kKeywords, word) != std::end(kKeywords);
        }

        [[nodiscard]] bool title_span_is_specific(std::string_view span) {
            // A title's backticked construct must be distinctive enough that
            // seeing it in a snippet is evidence. A bare `int`, `const`, or `==`
            // appears in almost every snippet and would drown the real hits.
            bool has_alpha     = false;
            bool has_non_alnum = false;
            for (char const c : span) {
                auto const value = static_cast<std::uint8_t>(c);
                if (std::isalpha(value) != 0) {
                    has_alpha = true;
                } else if (std::isdigit(value) == 0 && c != '_') {
                    has_non_alnum = true;
                }
            }
            if (!has_alpha) {
                return false;
            }
            if (span.size() < 4 && !has_non_alnum) {
                return false;
            }

            // Reject a span whose leading identifier is a language keyword:
            // `const`, `const&`, `const T`, `virtual`, and so on.
            std::size_t begin = 0;
            while (
              begin < span.size() && (std::isalnum(static_cast<std::uint8_t>(span[begin])) == 0 && span[begin] != '_'))
            {
                ++begin;
            }
            std::size_t end = begin;
            while (end < span.size() && (std::isalnum(static_cast<std::uint8_t>(span[end])) != 0 || span[end] == '_'))
            {
                ++end;
            }
            return !is_common_keyword(span.substr(begin, end - begin));
        }

        [[nodiscard]] std::vector<std::string> title_code_spans(section const& row) {
            std::vector<std::string> spans;
            std::string_view const   title = row.title;
            std::size_t              pos   = 0;
            while ((pos = title.find('`', pos)) != std::string_view::npos) {
                auto const end = title.find('`', pos + 1);
                if (end == std::string_view::npos) {
                    break;
                }
                auto const span = title.substr(pos + 1, end - pos - 1);
                if (!span.empty() && title_span_is_specific(span)) {
                    spans.emplace_back(span);
                }
                pos = end + 1;
            }
            return spans;
        }

        [[nodiscard]] std::vector<std::string> significant_words(std::string_view span) {
            std::vector<std::string> words;
            if (span.starts_with('#')) {
                words.emplace_back("#");
                span.remove_prefix(1);
            } else if (span.starts_with('=')) {
                words.emplace_back("=");
                span.remove_prefix(1);
            }
            auto const cut = span.find_first_of("([<{*&?,;!|+-/%^~");
            if (cut != std::string_view::npos) {
                span = span.substr(0, cut);
            }

            std::size_t i = 0;
            while (i < span.size()) {
                while (i < span.size() && std::isalnum(static_cast<std::uint8_t>(span[i])) == 0 && span[i] != '_') {
                    ++i;
                }
                auto const start = i;
                while (i < span.size() && (std::isalnum(static_cast<std::uint8_t>(span[i])) != 0 || span[i] == '_')) {
                    ++i;
                }
                if (start == i) {
                    continue;
                }
                auto       word      = std::string(span.substr(start, i - start));
                auto const has_alpha = std::ranges::any_of(word, [](char const c) {
                    return std::isalpha(static_cast<std::uint8_t>(c)) != 0;
                });
                if (has_alpha && word.size() >= 2) {
                    words.push_back(std::move(word));
                }
            }
            return words;
        }

        [[nodiscard]] bool contains_sequence(std::span<token const> tokens, std::span<std::string const> words) {
            if (words.empty()) {
                return false;
            }
            for (std::size_t i = 0; i < tokens.size(); ++i) {
                std::size_t j = 0;
                std::size_t k = i;
                while (j < words.size() && k < tokens.size()) {
                    auto const& text = tokens[k].text;
                    if (text.empty()) {
                        ++k;
                        continue;
                    }
                    if (text == words[j]) {
                        ++j;
                        ++k;
                        continue;
                    }
                    if (is_punctuation(text)) {
                        ++k;
                        continue;
                    }
                    break;
                }
                if (j == words.size()) {
                    return true;
                }
            }
            return false;
        }

        [[nodiscard]] bool magic_constant_context(std::vector<token> const& tokens, std::size_t index) {
            auto const previous = index == 0 ? std::string_view{} : std::string_view(tokens[index - 1].text);
            if (previous == "[" || previous == "case" || previous == ":" || previous == "#" || previous == "enum") {
                return true;
            }
            for (std::size_t k = index; k > 0 && k + 5 > index; --k) {
                auto const& text = tokens[k - 1].text;
                if (text == "const" || text == "constexpr" || text == "enum" || text == "case") {
                    return true;
                }
            }
            return false;
        }

        [[nodiscard]] bool is_type_keyword(std::string_view text) {
            static constexpr auto kTypes = std::to_array<std::string_view>({
              "auto",
              "bool",
              "char",
              "short",
              "int",
              "long",
              "float",
              "double",
              "void",
              "signed",
              "unsigned",
              "size_t",
              "ptrdiff_t",
              "wchar_t",
            });
            return std::ranges::find(kTypes, text) != std::end(kTypes);
        }

        // ES.9/NL.9 are about declaring a non-macro with an ALL_CAPS name. An
        // ALL_CAPS token in an expression is usually a macro from a header
        // (`INT_MAX`, `SIZE_MAX`), so only flag declaration contexts.
        [[nodiscard]] bool is_declaration_context(std::span<token const> tokens, std::size_t index) {
            if (index == 0) {
                return false;
            }
            auto const previous = std::string_view(tokens[index - 1].text);
            if (is_type_keyword(previous) || previous == "const" || previous == "constexpr" ||
                previous == "consteval" || previous == "constinit" || previous == "static" || previous == "inline" ||
                previous == "extern" || previous == "mutable" || previous == "volatile")
            {
                return true;
            }
            return (previous == "*" || previous == "&" || previous == "&&") && index >= 2 &&
                   is_type_keyword(tokens[index - 2].text);
        }

        struct [[nodiscard]] allocation {
            bool        array = false;
            std::size_t line  = 0;
        };

        struct [[nodiscard]] features {
            bool function    = false;
            bool klass       = false;
            bool template_   = false;
            bool loop        = false;
            bool allocation  = false;
            bool thread      = false;
            bool exception   = false;
            bool include     = false;
            bool namespace_  = false;
            bool enumeration = false;
            bool pointer     = false;
            bool constant    = false;
            bool std_        = false;
            bool c_style     = false;
        };

        [[nodiscard]] features collect_features(std::span<token const> tokens) {
            features result;
            for (auto const& token : tokens) {
                auto const& text = token.text;
                result.function  = result.function || text == "(";
                result.klass     = result.klass || text == "class" || text == "struct";
                result.template_ = result.template_ || text == "template";
                result.loop      = result.loop || text == "for" || text == "while" || text == "do";
                result.allocation =
                  result.allocation || text == "new" || text == "delete" || text == "malloc" || text == "free";
                result.thread      = result.thread || text == "thread" || text == "mutex" || text == "atomic" ||
                                     text == "async" || text == "future" || text == "lock" || text == "lock_guard" ||
                                     text == "unique_lock" || text == "scoped_lock";
                result.exception   = result.exception || text == "throw" || text == "try" || text == "catch";
                result.include     = result.include || text == "include";
                result.namespace_  = result.namespace_ || text == "namespace";
                result.enumeration = result.enumeration || text == "enum";
                result.pointer     = result.pointer || text == "*" || text == "&";
                result.constant    = result.constant || text == "const" || text == "constexpr";
                result.std_        = result.std_ || text == "std";
                result.c_style =
                  result.c_style || text == "malloc" || text == "free" || text == "printf" || text == "memcpy" ||
                  text == "strcpy" || text == "typedef" || text == "goto" || text == "NULL";
            }
            return result;
        }

        [[nodiscard]] bool category_matches(std::string_view key, features const& value) {
            if (key.starts_with("I.") || key.starts_with("F.") || key.starts_with("NR.")) {
                return value.function;
            }
            if (key.starts_with("C.")) {
                return value.klass;
            }
            if (key.starts_with("R.")) {
                return value.allocation || value.pointer;
            }
            if (key.starts_with("ES.")) {
                return true;
            }
            if (key.starts_with("T.")) {
                return value.template_ || value.klass;
            }
            if (key.starts_with("CP.")) {
                return value.thread;
            }
            if (key.starts_with("E.")) {
                return value.exception;
            }
            if (key.starts_with("Con.")) {
                return value.constant;
            }
            if (key.starts_with("Enum.")) {
                return value.enumeration;
            }
            if (key.starts_with("SF.")) {
                return value.include || value.namespace_;
            }
            if (key.starts_with("SL.")) {
                return value.std_ || value.include;
            }
            if (key.starts_with("CPL.")) {
                return value.c_style;
            }
            if (key.starts_with("Per.")) {
                return value.loop || value.function;
            }
            // P., A., FAQ., In., NL. and anything new are design-level guidance
            // that applies to any code; exhaustive mode reports them.
            return true;
        }

        inline constexpr auto kStructuralRules = std::to_array<std::string_view>({
          "ES.45",
          "ES.9",
          "NL.9",
          "R.5",
          "ES.60",
          "ES.61",
        });

        inline constexpr auto kAstRules = std::to_array<std::string_view>({
          "ES.48",   "ES.50",  "ES.49",    "C.146",    "R.11",  "R.5",      "ES.60",  "ES.61",  "ES.76",  "NR.6",
          "ES.75",   "ES.77",  "ES.70",    "ES.79",    "ES.71", "ES.74",    "ES.86",  "ES.73",  "ES.27",  "SL.con.1",
          "I.2",     "R.6",    "ES.20",    "ES.22",    "C.32",  "C.12",     "C.35",   "C.127",  "C.8",    "C.133",
          "NR.7",    "C.33",   "C.132",    "ES.34",    "F.55",  "C.46",     "C.37",   "C.36",   "R.10",   "R.1",
          "SL.io.3", "SL.4",   "SL.str.1", "SL.str.2", "C.90",  "SL.con.4", "SL.C.1", "ES.56",  "F.19",   "R.22",
          "R.23",    "CP.26",  "CP.61",    "CP.20",    "F.54",  "F.53",     "F.11",   "Enum.6", "Enum.3", "Enum.2",
          "T.43",    "SF.6",   "ES.30",    "ES.32",    "ES.31", "NL.9",     "SF.12",  "C.180",  "C.181",  "C.183",
          "T.150",   "P.5",    "E.2",      "E.3",      "E.14",  "E.17",     "E.15",   "E.31",   "F.48",   "F.49",
          "F.45",    "ES.105", "ES.47",
        });

    } // namespace

    std::unordered_set<std::string> specific_rule_keys() {
        std::unordered_set<std::string> keys;
        for (auto const& value : kPatterns) {
            if (!pattern_is_broad(value)) {
                keys.insert(std::string(value.rule));
            }
        }
        for (auto const value : kStructuralRules) {
            keys.insert(std::string(value));
        }
        for (auto const value : kAstRules) {
            keys.insert(std::string(value));
        }
        return keys;
    }

    bool title_has_code(section const& row) {
        return !title_code_spans(row).empty();
    }

    std::vector<hit> analyze(index const& idx, std::span<snippet_block const> blocks, bool exhaustive) {
        std::vector<hit>                hits;
        std::unordered_set<std::string> specific_rules;

        auto const record =
          [&](std::string_view   rule_key,
              bool               direct,
              std::string const& label,
              std::size_t        line,
              std::string_view   reason,
              bool               specific) {
              auto const rule = std::ranges::find_if(idx.rows, [&](section const& row) {
                  return std::string_view(row.key) == rule_key;
              });
              if (rule == idx.rows.end()) {
                  return;
              }
              if (specific) {
                  specific_rules.insert(std::string(rule_key));
              }

              auto existing = std::ranges::find_if(hits, [&](hit const& value) {
                  return value.rule == &*rule;
              });
              if (existing == hits.end()) {
                  hits.push_back({.rule = &*rule, .direct = direct, .items = {}});
                  existing = hits.end() - 1;
              }
              existing->direct = existing->direct || direct;

              auto const duplicate = std::ranges::any_of(existing->items, [&](evidence const& value) {
                  return value.label == label && value.line == line && value.reason == reason;
              });
              if (!duplicate) {
                  existing->items.push_back({.label = label, .line = line, .reason = std::string(reason)});
              }
          };

        for (auto const& block : blocks) {
            auto const tokens = tokenize(block.code);

            // Scope-aware allocation tracking: a name allocated in an inner scope
            // does not correlate with a delete in a sibling scope.
            std::vector<std::unordered_map<std::string, allocation>> scopes(1);

            for (std::size_t i = 0; i < tokens.size(); ++i) {
                auto const& current  = tokens[i].text;
                auto const  previous = i == 0 ? std::string_view{} : std::string_view(tokens[i - 1].text);
                auto const  next = i + 1 >= tokens.size() ? std::string_view{} : std::string_view(tokens[i + 1].text);
                auto const  line = block.first_line + tokens[i].line - 1;

                if (current == "{") {
                    scopes.emplace_back();
                } else if (current == "}" && scopes.size() > 1) {
                    scopes.pop_back();
                }

                // operator new/delete, placement new, deleted functions and a
                // cast without a template argument list are not the constructs
                // the catalog is about.
                if (previous == "operator" || (current == "new" && next == "(") ||
                    (current == "delete" && previous == "=") || (current.ends_with("_cast") && next != "<"))
                {
                    continue;
                }

                if (current == "new" && i >= 2 && is_identifier(tokens[i - 2].text)) {
                    // `p = new T`, `auto p(new T)`, and `auto p{new T}` all bind
                    // the allocation to `p`; a call argument does not.
                    bool const assignment = previous == "=";
                    bool const direct_init =
                      (previous == "(" || previous == "{") && i >= 3 && is_type_keyword(tokens[i - 3].text);
                    if (assignment || direct_init) {
                        bool array = false;
                        for (std::size_t k = i + 1; k < tokens.size(); ++k) {
                            auto const& text = tokens[k].text;
                            if (text == ";" || text == "," || text == "}" || text == ")") {
                                break;
                            }
                            if (text == "[") {
                                array = true;
                                break;
                            }
                            if (text == "(" || text == "{") {
                                break;
                            }
                        }
                        // A `{` initializer already opened a scope; bind to the
                        // enclosing one so the name survives the closing brace.
                        auto& target = previous == "{" && scopes.size() > 1 ? scopes[scopes.size() - 2] : scopes.back();
                        target[tokens[i - 2].text] = {.array = array, .line = line};
                    }
                }

                if (current == "delete") {
                    std::size_t name_index = i + 1;
                    bool        array      = false;
                    if (name_index < tokens.size() && tokens[name_index].text == "[") {
                        array = true;
                        if (name_index + 1 < tokens.size() && tokens[name_index + 1].text == "]") {
                            name_index += 2;
                        } else {
                            name_index += 1;
                        }
                    }

                    if (name_index < tokens.size() && is_identifier(tokens[name_index].text)) {
                        auto const name = tokens[name_index].text;
                        for (auto& scope : std::views::reverse(scopes)) {
                            auto const found = scope.find(name);
                            if (found == scope.end()) {
                                continue;
                            }
                            if (found->second.array != array) {
                                record("ES.61",
                                       true,
                                       block.label,
                                       line,
                                       "new[] and delete[] must match; this delete uses the other form.",
                                       true);
                            }
                            record("R.5",
                                   false,
                                   block.label,
                                   line,
                                   "A name assigned from new also appears after delete; consider a scoped object "
                                   "if its lifetime permits.",
                                   true);
                            record("ES.60",
                                   false,
                                   block.label,
                                   line,
                                   "delete outside a resource-management function.",
                                   true);
                            scope.erase(found);
                            break;
                        }
                    }
                }

                for (auto const& candidate : kPatterns) {
                    if ((exhaustive || !pattern_is_broad(candidate)) && matches_pattern(tokens, i, candidate)) {
                        record(candidate.rule, candidate.direct, block.label, line, candidate.reason, true);
                    }
                }

                if (is_numeric_literal(current) && !is_small_constant(current) && !magic_constant_context(tokens, i)) {
                    record("ES.45", false, block.label, line, "Magic constant; use a symbolic constant.", true);
                }

                if (is_all_caps_identifier(current) && is_declaration_context(tokens, i) && previous != "#" &&
                    previous != "define" && previous != "include" && previous != "ifdef" && previous != "ifndef" &&
                    previous != "defined" && current != "NULL" && current != "EOF" && current != "NDEBUG")
                {
                    record("ES.9", false, block.label, line, "ALL_CAPS name is not a macro.", true);
                    record("NL.9", false, block.label, line, "Use ALL_CAPS for macro names only.", true);
                }
            }

            for (auto const& finding : analyze_ast(block.code)) {
                record(finding.rule,
                       finding.direct,
                       block.label,
                       block.first_line + finding.line - 1,
                       finding.reason,
                       true);
            }
        }

        // Title-token fallback: every rule whose title names a code construct gets
        // at least one detector. This keeps the catalog useful for rules that are
        // too contextual for a token pattern or an AST check.
        for (auto const& block : blocks) {
            auto const tokens = tokenize(block.code);
            for (auto const& row : idx.rows) {
                if (row.key.empty() || specific_rules.contains(row.key)) {
                    continue;
                }
                for (auto const& span : title_code_spans(row)) {
                    auto const words = significant_words(span);
                    if (!contains_sequence(tokens, words)) {
                        continue;
                    }
                    record(row.key,
                           false,
                           block.label,
                           block.first_line,
                           "The snippet mentions `" + span + "`, which this rule discusses.",
                           false);
                    break;
                }
            }
        }

        // Exhaustive mode: one related hit for every rule in a category the
        // snippet exercises. This is the last-resort detector that guarantees
        // every guideline has at least one path from code to rule.
        if (exhaustive) {
            for (auto const& block : blocks) {
                auto const tokens = tokenize(block.code);
                auto const value  = collect_features(tokens);
                for (auto const& row : idx.rows) {
                    if (row.key.empty() || specific_rules.contains(row.key)) {
                        continue;
                    }
                    auto const already = std::ranges::any_of(hits, [&](hit const& item) {
                        return item.rule == &row;
                    });
                    if (already || !category_matches(row.key, value)) {
                        continue;
                    }
                    record(row.key,
                           false,
                           block.label,
                           block.first_line,
                           "Exhaustive mode: the snippet exercises this rule's category.",
                           false);
                }
            }
        }

        std::ranges::sort(hits, [&](hit const& a, hit const& b) {
            if (a.direct != b.direct) {
                return a.direct;
            }
            auto const a_line = a.items.empty() ? 0 : a.items.front().line;
            auto const b_line = b.items.empty() ? 0 : b.items.front().line;
            if (a_line != b_line) {
                return a_line < b_line;
            }
            return a.rule < b.rule;
        });
        return hits;
    }

} // namespace dana::cpp_core
