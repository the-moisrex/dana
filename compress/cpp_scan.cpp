#include "cpp_scan.hpp"

#include "../core/strings.hpp"
#include "../syntax/parser.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::compress::cpp {

    namespace {

        bool is_word_char(char c) {
            return std::isalnum(static_cast<std::uint8_t>(c)) != 0 || c == '_';
        }

        using dana::text::trim_view;

        bool has_word(std::string_view hay, std::string_view word) {
            std::size_t pos = 0;
            while ((pos = hay.find(word, pos)) != std::string_view::npos) {
                bool const left  = pos == 0 || !is_word_char(hay[pos - 1]);
                bool const right = pos + word.size() >= hay.size() || !is_word_char(hay[pos + word.size()]);
                if (left && right) {
                    return true;
                }
                ++pos;
            }
            return false;
        }

        // `raw` with each line trimmed, runs of spaces collapsed and blank lines
        // dropped, joined by newlines. Comment blanks left by the structural pass never
        // reach a signature (signatures are sliced from the original text).
        std::string normalize(std::string_view raw) {
            std::string out;
            std::size_t pos = 0;
            while (pos <= raw.size()) {
                std::size_t const nl   = raw.find('\n', pos);
                std::string_view  line = raw.substr(pos, nl == std::string_view::npos ? raw.size() - pos : nl - pos);
                line                   = trim_view(line);
                if (!line.empty()) {
                    if (!out.empty()) {
                        out.push_back('\n');
                    }
                    bool space = false;
                    for (char const c : line) {
                        if (c == ' ' || c == '\t') {
                            space = true;
                            continue;
                        }
                        if (space && !out.empty() && out.back() != '\n') {
                            out.push_back(' ');
                        }
                        space = false;
                        out.push_back(c);
                    }
                }
                if (nl == std::string_view::npos) {
                    break;
                }
                pos = nl + 1;
            }
            return out;
        }

        // Skip whitespace and any leading `[[…]]` attribute groups, so a name is
        // read from `struct [[nodiscard]] Foo` rather than from the attribute.
        std::size_t skip_attributes(std::string_view sig, std::size_t pos) {
            while (true) {
                while (pos < sig.size() && std::isspace(static_cast<std::uint8_t>(sig[pos])) != 0) {
                    ++pos;
                }
                if (pos + 1 >= sig.size() || sig[pos] != '[' || sig[pos + 1] != '[') {
                    return pos;
                }
                int depth = 0;
                for (; pos < sig.size(); ++pos) {
                    if (sig[pos] == '[') {
                        ++depth;
                    } else if (sig[pos] == ']' && --depth == 0) {
                        ++pos;
                        break;
                    }
                }
            }
        }

        std::string identifier_after(std::string_view sig, std::string_view keyword) {
            std::size_t pos = sig.find(keyword);
            if (pos == std::string_view::npos) {
                return {};
            }
            pos += keyword.size();
            pos  = skip_attributes(sig, pos);
            while (pos < sig.size() && !is_word_char(sig[pos])) {
                ++pos;
            }
            std::size_t const start = pos;
            while (pos < sig.size() && is_word_char(sig[pos])) {
                ++pos;
            }
            return std::string(sig.substr(start, pos - start));
        }

        std::string enum_name(std::string_view sig) {
            std::size_t pos = sig.find("enum");
            if (pos == std::string_view::npos) {
                return {};
            }
            pos += std::string_view("enum").size();
            pos  = skip_attributes(sig, pos);
            while (pos < sig.size() && std::isspace(static_cast<std::uint8_t>(sig.at(pos))) != 0) {
                ++pos;
            }
            if (pos >= sig.size() || !is_word_char(sig.at(pos))) {
                return {};
            }
            auto const read_word = [&] {
                std::size_t const start = pos;
                while (pos < sig.size() && is_word_char(sig.at(pos))) {
                    ++pos;
                }
                return sig.substr(start, pos - start);
            };
            auto const first = read_word();
            if (first == "class" || first == "struct") {
                pos = skip_attributes(sig, pos);
                while (pos < sig.size() && std::isspace(static_cast<std::uint8_t>(sig.at(pos))) != 0) {
                    ++pos;
                }
                if (pos >= sig.size() || !is_word_char(sig.at(pos))) {
                    return {};
                }
                return std::string(read_word());
            }
            return std::string(first);
        }

        std::string namespace_name(std::string_view sig) {
            std::size_t pos = sig.find("namespace");
            if (pos == std::string_view::npos) {
                return {};
            }
            pos                        += std::string_view("namespace").size();
            pos                         = skip_attributes(sig, pos);
            std::size_t const      end  = sig.find('{', pos);
            std::string_view const rest =
              trim_view(sig.substr(pos, end == std::string_view::npos ? sig.size() - pos : end - pos));
            return std::string(rest);
        }

        std::string last_identifier(std::string_view sig) {
            std::size_t i = sig.size();
            while (i > 0) {
                while (i > 0 && !is_word_char(sig[i - 1])) {
                    --i;
                }
                std::size_t const end = i;
                while (i > 0 && is_word_char(sig[i - 1])) {
                    --i;
                }
                if (end > i) {
                    return std::string(sig.substr(i, end - i));
                }
            }
            return {};
        }

        std::string variable_name(std::string_view sig) {
            std::size_t const cut = sig.find_first_of("=[");
            return last_identifier(sig.substr(0, cut));
        }

        std::string name_before_paren(std::string_view sig) {
            std::size_t const p = sig.find('(');
            return last_identifier(sig.substr(0, p == std::string_view::npos ? sig.size() : p));
        }

        // Remove a leading `template <…>` (balanced angle brackets) so the container
        // keyword that follows is classified correctly.
        std::string_view strip_template(std::string_view sig) {
            std::string_view const s = trim_view(sig);
            if (!s.starts_with("template")) {
                return s;
            }
            std::size_t i = std::string_view("template").size();
            if (i < s.size() && is_word_char(s[i])) {
                return s;
            }
            while (i < s.size() && std::isspace(static_cast<std::uint8_t>(s[i])) != 0) {
                ++i;
            }
            if (i >= s.size() || s[i] != '<') {
                return s;
            }
            int depth = 0;
            for (; i < s.size(); ++i) {
                if (s[i] == '<') {
                    ++depth;
                } else if (s[i] == '>' && --depth == 0) {
                    ++i;
                    break;
                }
            }
            return trim_view(s.substr(i));
        }

        std::string clean_line_comment(std::string_view raw) {
            std::size_t i = 0;
            while (i < raw.size() && raw[i] == '/') {
                ++i;
            }
            return std::string(trim_view(raw.substr(i)));
        }

        std::string clean_block_comment(std::string_view raw) {
            std::string_view body = raw;
            if (body.starts_with("/*")) {
                body = body.substr(2);
            }
            if (body.ends_with("*/")) {
                body.remove_suffix(2);
            }
            std::vector<std::string> lines;
            for (auto const& line : text::split_lines(body, true)) {
                std::string_view l = trim_view(line);
                if (!l.empty() && l.front() == '*') {
                    l.remove_prefix(1);
                    if (!l.empty() && l.front() == ' ') {
                        l.remove_prefix(1);
                    }
                }
                lines.emplace_back(l);
            }
            while (!lines.empty() && lines.back().empty()) {
                lines.pop_back();
            }
            while (!lines.empty() && lines.front().empty()) {
                lines.erase(lines.begin());
            }
            std::string out;
            for (auto const& line : lines) {
                if (!out.empty()) {
                    out.push_back('\n');
                }
                out += line;
            }
            return out;
        }

        struct comment {
            std::size_t start_line = 0;
            std::size_t end_line   = 0;
            std::string text;
            bool        trailing = false; // code precedes it on its first line
        };

        std::size_t skip_quoted(std::string_view text, std::size_t i, char quote, std::string& code) {
            ++i;
            while (i < text.size()) {
                char const c = text[i];
                if (c == '\\') {
                    i += i + 1 < text.size() ? 2 : 1;
                    continue;
                }
                if (c == '\n') {
                    code[i] = '\n';
                }
                if (c == quote) {
                    ++i;
                    break;
                }
                ++i;
            }
            return i;
        }

        std::size_t skip_raw(std::string_view text, std::size_t i, std::string& code) {
            std::size_t const open = text.find('(', i + 2);
            if (open == std::string_view::npos) {
                return i + 1;
            }
            std::string const delimiter(text.substr(i + 2, open - (i + 2)));
            std::string const closer = ")" + delimiter + "\"";
            std::size_t const close  = text.find(closer, open + 1);
            std::size_t const end    = close == std::string_view::npos ? text.size() : close + closer.size();
            for (std::size_t k = i; k < end; ++k) {
                if (text[k] == '\n') {
                    code[k] = '\n';
                }
            }
            return end;
        }

        // The structural view: `code` is as long as `text`, with comments and string
        // literals blanked to spaces (newlines preserved), so braces/parens in them are
        // invisible. Comments are collected for doc attachment.
        struct stripped {
            std::string              code;
            std::vector<std::size_t> line_starts;
        };

        stripped strip_impl(std::string_view text, std::vector<comment>* comments) {
            stripped out;
            out.code.assign(text.size(), ' ');
            out.line_starts.push_back(0);
            for (std::size_t i = 0; i < text.size(); ++i) {
                if (text[i] == '\n') {
                    out.line_starts.push_back(i + 1);
                    out.code[i] = '\n';
                }
            }
            auto const line_of = [&](std::size_t index) {
                auto const it = std::upper_bound(out.line_starts.begin(), out.line_starts.end(), index);
                return static_cast<std::size_t>(it - out.line_starts.begin());
            };
            auto const trailing_of = [&](std::size_t index) {
                std::size_t const newline = index == 0 ? std::string_view::npos : text.rfind('\n', index - 1);
                std::size_t const start   = newline == std::string_view::npos ? 0 : newline + 1;
                for (std::size_t k = start; k < index; ++k) {
                    if (std::isspace(static_cast<std::uint8_t>(text[k])) == 0) {
                        return true;
                    }
                }
                return false;
            };

            std::size_t i = 0;
            while (i < text.size()) {
                char const c = text[i];
                if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
                    std::size_t end = text.find('\n', i);
                    if (end == std::string_view::npos) {
                        end = text.size();
                    }
                    if (comments != nullptr) {
                        comments->push_back(comment{
                          .start_line = line_of(i),
                          .end_line   = line_of(end == 0 ? 0 : end - 1),
                          .text       = clean_line_comment(text.substr(i, end - i)),
                          .trailing   = trailing_of(i),
                        });
                    }
                    i = end;
                    continue;
                }
                if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
                    std::size_t const close = text.find("*/", i + 2);
                    std::size_t const end   = close == std::string_view::npos ? text.size() : close + 2;
                    if (comments != nullptr) {
                        comments->push_back(comment{
                          .start_line = line_of(i),
                          .end_line   = line_of(end - 1),
                          .text       = clean_block_comment(text.substr(i, end - i)),
                          .trailing   = trailing_of(i),
                        });
                    }
                    for (std::size_t k = i; k < end; ++k) {
                        if (text[k] == '\n') {
                            out.code[k] = '\n';
                        }
                    }
                    i = end;
                    continue;
                }
                if (c == '"') {
                    i = skip_quoted(text, i, '"', out.code);
                    continue;
                }
                if (c == '\'') {
                    i = skip_quoted(text, i, '\'', out.code);
                    continue;
                }
                if (c == 'R' && i + 1 < text.size() && text[i + 1] == '"') {
                    i = skip_raw(text, i, out.code);
                    continue;
                }
                out.code[i] = c;
                ++i;
            }
            return out;
        }

        stripped strip(std::string_view text, std::vector<comment>& comments) {
            return strip_impl(text, &comments);
        }

        std::size_t skip_brace(std::string_view code, std::size_t open) {
            int depth = 0;
            for (std::size_t k = open; k < code.size(); ++k) {
                if (code[k] == '{') {
                    ++depth;
                } else if (code[k] == '}' && --depth == 0) {
                    return k + 1;
                }
            }
            return code.size();
        }

        bool is_access(std::string_view head) {
            static constexpr std::array<std::string_view, 5> words =
              {"public", "private", "protected", "signals", "slots"};
            return std::ranges::any_of(words, [&](std::string_view word) {
                return head == word || head == "public " + std::string(word);
            });
        }

        void classify(symbol& sym, bool opening) {
            std::string_view const sig = strip_template(sym.signature);
            if (opening) {
                if (has_word(sig, "namespace")) {
                    sym.kind      = "namespace";
                    sym.name      = namespace_name(sig);
                    sym.container = true;
                } else if (has_word(sig, "class")) {
                    sym.kind      = "class";
                    sym.name      = identifier_after(sig, "class");
                    sym.container = true;
                } else if (has_word(sig, "struct")) {
                    sym.kind      = "struct";
                    sym.name      = identifier_after(sig, "struct");
                    sym.container = true;
                } else if (has_word(sig, "union")) {
                    sym.kind      = "union";
                    sym.name      = identifier_after(sig, "union");
                    sym.container = true;
                } else if (has_word(sig, "extern")) {
                    sym.kind      = "extern";
                    sym.container = true;
                } else if (has_word(sig, "enum")) {
                    sym.kind     = "enum";
                    sym.name     = enum_name(sig);
                    sym.verbatim = true;
                } else {
                    sym.kind     = "function";
                    sym.name     = name_before_paren(sig);
                    sym.has_body = true;
                }
                return;
            }
            if (has_word(sig, "using")) {
                sym.kind = "using";
                sym.name = identifier_after(sig, "using");
            } else if (has_word(sig, "typedef")) {
                sym.kind = "typedef";
                sym.name = last_identifier(sig);
            } else if (sig.contains('(')) {
                sym.kind = "function";
                sym.name = name_before_paren(sig);
            } else if (has_word(sig, "class")) {
                sym.kind = "class";
                sym.name = identifier_after(sig, "class");
            } else if (has_word(sig, "struct")) {
                sym.kind = "struct";
                sym.name = identifier_after(sig, "struct");
            } else {
                sym.kind = "variable";
                sym.name = variable_name(sig);
            }
        }

    } // namespace

    std::string structural_view(std::string_view text) {
        return strip_impl(text, nullptr).code;
    }

    namespace {

        scan_result scan_heuristic(std::string_view text) {
            std::vector<comment>   comments;
            stripped const         data = strip(text, comments);
            std::string_view const code = data.code;

            auto const line_of = [&](std::size_t index) {
                auto const it = std::upper_bound(data.line_starts.begin(), data.line_starts.end(), index);
                return static_cast<std::size_t>(it - data.line_starts.begin());
            };

            scan_result              result;
            std::vector<std::size_t> container_depth;  // depth of each open container
            std::vector<std::size_t> container_symbol; // index of each open container's symbol
            std::size_t              paren      = 0;
            std::size_t              bracket    = 0;
            bool                     in_stmt    = false;
            std::size_t              stmt_start = 0;

            auto const attach_doc = [&](symbol& sym) {
                std::size_t want = sym.line > 0 ? sym.line - 1 : 0;
                std::string doc_text;
                for (auto it = comments.rbegin(); it != comments.rend() && want > 0; ++it) {
                    if (it->end_line > want) {
                        continue;
                    }
                    if (it->end_line != want) {
                        break;
                    }
                    if (it->trailing) {
                        break;
                    }
                    if (!doc_text.empty()) {
                        doc_text.insert(0, "\n");
                    }
                    doc_text.insert(0, it->text);
                    want = it->start_line > 0 ? it->start_line - 1 : 0;
                }
                sym.doc = std::move(doc_text);
            };

            auto const emit = [&](std::string signature, std::size_t line, std::size_t depth) {
                symbol sym;
                sym.signature = std::move(signature);
                sym.line      = line;
                sym.end_line  = line;
                sym.depth     = depth;
                return sym;
            };

            std::size_t i = 0;
            while (i < code.size()) {
                char const c = code[i];
                if (!in_stmt) {
                    if (std::isspace(static_cast<std::uint8_t>(c)) != 0) {
                        ++i;
                        continue;
                    }
                    if (c == '#') {
                        std::size_t end = i;
                        while (end < code.size()) {
                            std::size_t const nl = code.find('\n', end);
                            if (nl == std::string_view::npos) {
                                end = code.size();
                                break;
                            }
                            bool const continued = nl > 0 && code[nl - 1] == '\\';
                            end                  = nl;
                            if (!continued) {
                                break;
                            }
                            ++end;
                        }
                        std::string const directive = normalize(text.substr(i, end - i));
                        if (directive.starts_with("#include")) {
                            result.includes.push_back(directive);
                        } else if (directive.starts_with("#define")) {
                            result.macros.push_back(directive);
                        }
                        i = end;
                        continue;
                    }
                    if (c == '}') {
                        if (!container_depth.empty()) {
                            std::size_t const close_line = line_of(i);
                            symbol            sym;
                            sym.close    = true;
                            sym.depth    = container_depth.size() - 1;
                            sym.line     = close_line;
                            sym.end_line = close_line;
                            result.symbols.push_back(std::move(sym));
                            if (!container_symbol.empty()) {
                                result.symbols[container_symbol.back()].end_line = close_line;
                                container_symbol.pop_back();
                            }
                            container_depth.pop_back();
                        }
                        ++i;
                        continue;
                    }
                    in_stmt    = true;
                    stmt_start = i;
                }

                if (c == '(') {
                    ++paren;
                    ++i;
                    continue;
                }
                if (c == ')') {
                    if (paren > 0) {
                        --paren;
                    }
                    ++i;
                    continue;
                }
                if (c == '[') {
                    ++bracket;
                    ++i;
                    continue;
                }
                if (c == ']') {
                    if (bracket > 0) {
                        --bracket;
                    }
                    ++i;
                    continue;
                }

                bool const top = paren == 0 && bracket == 0;

                if (c == ':' && top && (i == 0 || code[i - 1] != ':') && (i + 1 >= code.size() || code[i + 1] != ':')) {
                    std::string const head = normalize(text.substr(stmt_start, i - stmt_start));
                    if (is_access(head)) {
                        symbol sym = emit(head, line_of(stmt_start), container_depth.size());
                        sym.kind   = "access";
                        result.symbols.push_back(std::move(sym));
                        in_stmt = false;
                    }
                    ++i;
                    continue;
                }

                if (c == '{' && top) {
                    std::string const header = normalize(text.substr(stmt_start, i - stmt_start));
                    if (header.ends_with('=')) {
                        // A brace initializer (`= { … }`): not a declaration.
                        i       = skip_brace(code, i);
                        in_stmt = false;
                        continue;
                    }
                    symbol sym = emit(header, line_of(stmt_start), container_depth.size());
                    classify(sym, true);
                    if (sym.kind == "enum") {
                        std::size_t end = skip_brace(code, i);
                        while (end < code.size() && std::isspace(static_cast<std::uint8_t>(code[end])) != 0) {
                            ++end;
                        }
                        if (end < code.size() && code[end] == ';') {
                            ++end;
                        }
                        sym.signature = normalize(text.substr(stmt_start, end - stmt_start));
                        sym.end_line  = line_of(end == 0 ? 0 : end - 1);
                        attach_doc(sym);
                        result.symbols.push_back(std::move(sym));
                        i       = end;
                        in_stmt = false;
                        continue;
                    }
                    attach_doc(sym);
                    bool const container = sym.container;
                    result.symbols.push_back(std::move(sym));
                    if (container) {
                        container_depth.push_back(container_depth.size());
                        container_symbol.push_back(result.symbols.size() - 1);
                        ++i;
                    } else {
                        i                              = skip_brace(code, i);
                        result.symbols.back().end_line = line_of(i == 0 ? 0 : i - 1);
                    }
                    in_stmt = false;
                    continue;
                }

                if (c == ';' && top) {
                    std::string const signature = normalize(text.substr(stmt_start, i - stmt_start));
                    if (!signature.empty()) {
                        symbol sym   = emit(signature, line_of(stmt_start), container_depth.size());
                        sym.end_line = line_of(i);
                        classify(sym, false);
                        attach_doc(sym);
                        result.symbols.push_back(std::move(sym));
                    }
                    in_stmt = false;
                    ++i;
                    continue;
                }

                ++i;
            }

            return result;
        }

    } // namespace

    namespace {

        constexpr std::string_view kStructureQuery = R"QUERY(
(preproc_include) @include
(preproc_def) @macro
(preproc_function_def) @macro
(comment) @comment
(field_declaration_list (access_specifier) @access)

(namespace_definition body: (_) @body) @decl
(class_specifier body: (_) @body) @decl
(struct_specifier body: (_) @body) @decl
(union_specifier body: (_) @body) @decl
(enum_specifier body: (_) @body) @decl
(function_definition body: (_) @body) @decl
(linkage_specification body: (_) @body) @decl

(declaration declarator: (_) @declarator) @decl
(field_declaration declarator: (_) @declarator) @decl
(type_definition declarator: (_) @declarator) @decl
(alias_declaration) @decl
(using_declaration) @decl
(namespace_alias_definition) @decl
(concept_definition) @decl
(template_declaration) @template
(lambda_expression) @lambda
)QUERY";

        constexpr std::uint32_t kNoCapture = std::numeric_limits<std::uint32_t>::max();

        enum class ts_role : std::uint8_t {
            decl,
            include,
            macro,
            comment,
            access,
            template_decl,
            lambda,
        };

        struct ts_event {
            syntax::query_capture capture{};
            syntax::query_capture body{};
            syntax::query_capture declarator{};
            ts_role               role           = ts_role::decl;
            bool                  has_body       = false;
            bool                  has_declarator = false;
        };

        struct ts_query_ids {
            std::uint32_t decl        = kNoCapture;
            std::uint32_t body        = kNoCapture;
            std::uint32_t declarator  = kNoCapture;
            std::uint32_t include     = kNoCapture;
            std::uint32_t macro       = kNoCapture;
            std::uint32_t comment     = kNoCapture;
            std::uint32_t access      = kNoCapture;
            std::uint32_t template_id = kNoCapture;
            std::uint32_t lambda      = kNoCapture;
        };

        struct ts_query_cache {
            bool                         attempted = false;
            std::optional<syntax::query> query;
            ts_query_ids                 ids;
        };

        ts_query_cache& structure_query(syntax::document const& doc) {
            static thread_local ts_query_cache cache;
            if (cache.attempted) {
                return cache;
            }
            cache.attempted = true;
            auto compiled   = doc.compile_query(kStructureQuery);
            if (!compiled.has_value()) {
                return cache;
            }
            cache.query      = std::move(*compiled);
            auto const id_of = [&](std::string_view name) {
                return cache.query->capture_id(name).value_or(kNoCapture);
            };
            cache.ids.decl        = id_of("decl");
            cache.ids.body        = id_of("body");
            cache.ids.declarator  = id_of("declarator");
            cache.ids.include     = id_of("include");
            cache.ids.macro       = id_of("macro");
            cache.ids.comment     = id_of("comment");
            cache.ids.access      = id_of("access");
            cache.ids.template_id = id_of("template");
            cache.ids.lambda      = id_of("lambda");
            return cache;
        }

        std::size_t line_of_end(syntax::point end_point) {
            if (end_point.column > 0) {
                return static_cast<std::size_t>(end_point.row) + 1;
            }
            return end_point.row == 0 ? 1 : static_cast<std::size_t>(end_point.row);
        }

        bool has_code_before(std::string_view text, std::uint32_t begin) {
            if (begin == 0 || begin > text.size()) {
                return false;
            }
            auto const        newline    = text.rfind('\n', static_cast<std::size_t>(begin) - 1);
            std::size_t const line_start = newline == std::string_view::npos ? 0 : newline + 1;
            for (std::size_t index = line_start; index < begin; ++index) {
                if (std::isspace(static_cast<std::uint8_t>(text.at(index))) == 0) {
                    return true;
                }
            }
            return false;
        }

        void classify_tree_symbol(
          symbol&          sym,
          std::string_view type,
          std::string_view sig,
          std::string_view declarator_type = {},
          std::string_view declarator_text = {}) {
            if (type == "function_definition") {
                sym.kind     = "function";
                sym.name     = name_before_paren(sig);
                sym.has_body = true;
                return;
            }
            if (type == "access_specifier") {
                sym.kind = "access";
                return;
            }
            if (type == "concept_definition") {
                sym.kind = "concept";
                sym.name = identifier_after(sig, "concept");
                return;
            }
            if (type == "enum_specifier") {
                sym.kind     = "enum";
                sym.name     = enum_name(sig);
                sym.verbatim = true;
                return;
            }
            if (type == "namespace_definition") {
                sym.kind      = "namespace";
                sym.name      = namespace_name(sig);
                sym.container = true;
                return;
            }
            if (type == "class_specifier") {
                sym.kind      = "class";
                sym.name      = identifier_after(sig, "class");
                sym.container = true;
                return;
            }
            if (type == "struct_specifier") {
                sym.kind      = "struct";
                sym.name      = identifier_after(sig, "struct");
                sym.container = true;
                return;
            }
            if (type == "union_specifier") {
                sym.kind      = "union";
                sym.name      = identifier_after(sig, "union");
                sym.container = true;
                return;
            }
            if (type == "linkage_specification") {
                sym.kind      = "extern";
                sym.container = true;
                return;
            }
            if (type == "alias_declaration") {
                sym.kind = "using";
                sym.name = identifier_after(sig, "using");
                return;
            }
            if (type == "using_declaration") {
                sym.kind = "using";
                sym.name = last_identifier(sig);
                return;
            }
            if (type == "namespace_alias_definition") {
                sym.kind = "namespace";
                sym.name = identifier_after(sig, "namespace");
                return;
            }
            if (type == "type_definition") {
                sym.kind = "typedef";
                sym.name = declarator_text.empty() ? last_identifier(sig) : last_identifier(declarator_text);
                return;
            }
            if ((type == "declaration" || type == "field_declaration") && !declarator_type.empty()) {
                if (declarator_text.starts_with('(')) {
                    auto const open  = declarator_text.find('(');
                    auto const close = declarator_text.find(')', open + 1);
                    sym.kind         = "variable";
                    sym.name         = last_identifier(
                      close == std::string_view::npos ? declarator_text
                                                      : declarator_text.substr(open + 1, close - open - 1));
                    return;
                }
                bool is_function = false;
                if (declarator_type == "function_declarator") {
                    is_function = true;
                } else if (declarator_type == "pointer_declarator" || declarator_type == "reference_declarator" ||
                           declarator_type == "array_declarator")
                {
                    auto const paren = declarator_text.find('(');
                    is_function      = paren != std::string_view::npos && paren > 0;
                }
                if (is_function) {
                    sym.kind = "function";
                    sym.name = name_before_paren(declarator_text);
                } else {
                    sym.kind = "variable";
                    sym.name = variable_name(declarator_text);
                }
                return;
            }
            if (has_word(sig, "using")) {
                sym.kind = "using";
                sym.name = identifier_after(sig, "using");
            } else if (has_word(sig, "typedef")) {
                sym.kind = "typedef";
                sym.name = last_identifier(sig);
            } else if (has_word(sig, "concept")) {
                sym.kind = "concept";
                sym.name = identifier_after(sig, "concept");
            } else if (sig.contains('(')) {
                sym.kind = "function";
                sym.name = name_before_paren(sig);
            } else if (has_word(sig, "class")) {
                sym.kind = "class";
                sym.name = identifier_after(sig, "class");
            } else if (has_word(sig, "struct")) {
                sym.kind = "struct";
                sym.name = identifier_after(sig, "struct");
            } else if (has_word(sig, "union")) {
                sym.kind = "union";
                sym.name = identifier_after(sig, "union");
            } else if (has_word(sig, "enum")) {
                sym.kind = "enum";
                sym.name = enum_name(sig);
            } else if (has_word(sig, "namespace")) {
                sym.kind = "namespace";
                sym.name = namespace_name(sig);
            } else {
                sym.kind = "variable";
                sym.name = variable_name(sig);
            }
        }

        std::optional<scan_result> scan_tree_sitter(std::string_view text) {
            auto doc = syntax::document::parse("cpp", text);
            if (!doc.has_value() || doc->has_error()) {
                return std::nullopt;
            }
            auto& cache = structure_query(*doc);
            if (!cache.query.has_value()) {
                return std::nullopt;
            }
            auto const& query = *cache.query;
            auto const& ids   = cache.ids;

            std::vector<ts_event> events;
            ts_event              current;
            bool                  has_current   = false;
            std::uint32_t         current_match = 0;
            auto const            flush         = [&] {
                if (has_current) {
                    events.push_back(current);
                    has_current = false;
                }
            };

            doc->for_each_capture(query, [&](syntax::query_capture const& capture) {
                if (!has_current || capture.match_id != current_match) {
                    flush();
                    current       = ts_event{};
                    current_match = capture.match_id;
                    has_current   = true;
                }
                auto const capture_id = capture.capture_id;
                if (capture_id == ids.decl) {
                    current.capture = capture;
                    current.role    = ts_role::decl;
                } else if (capture_id == ids.body) {
                    current.body     = capture;
                    current.has_body = true;
                } else if (capture_id == ids.declarator) {
                    current.declarator     = capture;
                    current.has_declarator = true;
                } else if (capture_id == ids.include) {
                    current.capture = capture;
                    current.role    = ts_role::include;
                } else if (capture_id == ids.macro) {
                    current.capture = capture;
                    current.role    = ts_role::macro;
                } else if (capture_id == ids.comment) {
                    current.capture = capture;
                    current.role    = ts_role::comment;
                } else if (capture_id == ids.access) {
                    current.capture = capture;
                    current.role    = ts_role::access;
                } else if (capture_id == ids.template_id) {
                    current.capture = capture;
                    current.role    = ts_role::template_decl;
                } else if (capture_id == ids.lambda) {
                    current.capture = capture;
                    current.role    = ts_role::lambda;
                }
            });
            flush();

            std::ranges::sort(events, [](ts_event const& left, ts_event const& right) {
                if (left.capture.begin != right.capture.begin) {
                    return left.capture.begin < right.capture.begin;
                }
                if (left.capture.end != right.capture.end) {
                    return left.capture.end > right.capture.end;
                }
                if (left.has_declarator && right.has_declarator) {
                    return left.declarator.begin < right.declarator.begin;
                }
                return left.has_declarator && !right.has_declarator;
            });

            struct template_range {
                std::uint32_t begin = 0;
                std::uint32_t end   = 0;
                syntax::point start;
            };

            struct block_range {
                std::uint32_t begin = 0;
                std::uint32_t end   = 0;
            };

            struct decl_entry {
                ts_event const*  event = nullptr;
                std::string_view type;
            };

            std::vector<template_range> templates;
            std::vector<block_range>    blocks;
            std::vector<comment>        comments;
            std::vector<decl_entry>     declarations;
            scan_result                 result;

            for (auto const& event : events) {
                auto const type = doc->type_name(event.capture.node_type);
                switch (event.role) {
                    case ts_role::include:
                        result.includes.push_back(
                          normalize(text.substr(event.capture.begin, event.capture.end - event.capture.begin)));
                        break;
                    case ts_role::macro:
                        result.macros.push_back(
                          normalize(text.substr(event.capture.begin, event.capture.end - event.capture.begin)));
                        break;
                    case ts_role::comment: {
                        auto const raw     = text.substr(event.capture.begin, event.capture.end - event.capture.begin);
                        auto       cleaned = raw.starts_with("//") ? clean_line_comment(raw) : clean_block_comment(raw);
                        comments.push_back(comment{
                          .start_line = static_cast<std::size_t>(event.capture.start.row) + 1,
                          .end_line   = line_of_end(event.capture.end_point),
                          .text       = std::move(cleaned),
                          .trailing   = has_code_before(text, event.capture.begin),
                        });
                        break;
                    }
                    case ts_role::template_decl:
                        templates.push_back(template_range{
                          .begin = event.capture.begin,
                          .end   = event.capture.end,
                          .start = event.capture.start,
                        });
                        break;
                    case ts_role::lambda:
                        blocks.push_back(block_range{.begin = event.capture.begin, .end = event.capture.end});
                        break;
                    case ts_role::access:
                    case ts_role::decl:
                        if (type == "function_definition") {
                            blocks.push_back(block_range{.begin = event.capture.begin, .end = event.capture.end});
                        }
                        declarations.push_back(decl_entry{.event = &event, .type = type});
                        break;
                }
            }

            struct container_range {
                std::uint32_t begin      = 0;
                std::uint32_t end        = 0;
                std::uint32_t body_begin = 0;
                std::string   name;
            };

            std::vector<container_range> container_ranges;
            for (auto const& entry : declarations) {
                auto const type = entry.type;
                if (type == "namespace_definition" || type == "class_specifier" || type == "struct_specifier" ||
                    type == "union_specifier" || type == "enum_specifier")
                {
                    auto const& event      = *entry.event;
                    auto const  body_begin = event.has_body ? event.body.begin : event.capture.end;
                    auto const  sig = normalize(text.substr(event.capture.begin, body_begin - event.capture.begin));
                    symbol      temp;
                    classify_tree_symbol(temp, type, sig);
                    container_ranges.push_back(container_range{
                      .begin      = event.capture.begin,
                      .end        = event.capture.end,
                      .body_begin = body_begin,
                      .name       = std::move(temp.name),
                    });
                }
            }

            std::vector<decl_entry> filtered;
            filtered.reserve(declarations.size());
            for (auto const& entry : declarations) {
                auto const& event = *entry.event;
                auto const  type  = entry.type;
                if (type == "access_specifier") {
                    if (doc->type_name(event.capture.parent_type) != "field_declaration_list") {
                        continue;
                    }
                } else if (type == "linkage_specification") {
                    if (!event.has_body || doc->type_name(event.body.node_type) != "declaration_list") {
                        continue;
                    }
                } else if (type == "declaration" || type == "field_declaration" || type == "type_definition") {
                    auto const contained = std::ranges::find_if(container_ranges, [&](container_range const& range) {
                        return range.begin >= event.capture.begin && range.end <= event.capture.end &&
                               (range.begin != event.capture.begin || range.end != event.capture.end);
                    });
                    if (contained != container_ranges.end()) {
                        if (type != "type_definition") {
                            continue;
                        }
                        auto const alias =
                          event.has_declarator
                            ? last_identifier(
                                text.substr(event.declarator.begin, event.declarator.end - event.declarator.begin))
                            : std::string{};
                        if (!contained->name.empty() && alias == contained->name) {
                            continue;
                        }
                    }
                }
                bool const inside_block = std::ranges::any_of(blocks, [&](block_range const& range) {
                    return event.capture.begin > range.begin && event.capture.end <= range.end;
                });
                if (inside_block) {
                    continue;
                }
                if (!filtered.empty()) {
                    auto const& previous = filtered.back();
                    if (previous.event->capture.begin == event.capture.begin &&
                        previous.event->capture.end == event.capture.end && previous.type == type &&
                        (type == "declaration" || type == "field_declaration" || type == "type_definition"))
                    {
                        filtered.back() = entry;
                        continue;
                    }
                }
                filtered.push_back(entry);
            }

            struct open_container {
                std::size_t   symbol_index = 0;
                std::uint32_t body_end     = 0;
                std::size_t   close_line   = 0;
            };

            std::vector<open_container> stack;
            auto const                  close_due = [&](std::uint32_t offset) {
                while (!stack.empty() && stack.back().body_end <= offset) {
                    auto const open = stack.back();
                    stack.pop_back();
                    result.symbols.at(open.symbol_index).end_line = open.close_line;
                    symbol close;
                    close.close    = true;
                    close.depth    = stack.size();
                    close.line     = open.close_line;
                    close.end_line = open.close_line;
                    result.symbols.push_back(std::move(close));
                }
            };
            auto const attach_doc = [&](symbol& sym) {
                std::size_t want = sym.line > 0 ? sym.line - 1 : 0;
                std::string doc_text;
                for (auto it = comments.rbegin(); it != comments.rend() && want > 0; ++it) {
                    if (it->end_line > want) {
                        continue;
                    }
                    if (it->end_line != want) {
                        break;
                    }
                    if (it->trailing) {
                        break;
                    }
                    if (!doc_text.empty()) {
                        doc_text.insert(0, "\n");
                    }
                    doc_text.insert(0, it->text);
                    want = it->start_line > 0 ? it->start_line - 1 : 0;
                }
                sym.doc = std::move(doc_text);
            };

            for (auto const& entry : filtered) {
                auto const& event = *entry.event;
                auto const  type  = entry.type;
                close_due(event.capture.begin);

                std::uint32_t start       = event.capture.begin;
                syntax::point start_point = event.capture.start;
                if (doc->type_name(event.capture.parent_type) == "template_declaration") {
                    for (auto const& range : templates) {
                        if (range.begin <= event.capture.begin && range.end >= event.capture.end && range.begin < start)
                        {
                            start       = range.begin;
                            start_point = range.start;
                        }
                    }
                }

                std::string_view declarator_type;
                std::string_view declarator_text;
                if (event.has_declarator) {
                    declarator_type = doc->type_name(event.declarator.node_type);
                    declarator_text =
                      text.substr(event.declarator.begin, event.declarator.end - event.declarator.begin);
                }

                symbol sym;
                sym.line  = static_cast<std::size_t>(start_point.row) + 1;
                sym.depth = stack.size();

                if (type == "type_definition") {
                    auto const contained = std::ranges::find_if(container_ranges, [&](container_range const& range) {
                        return range.begin >= event.capture.begin && range.end <= event.capture.end &&
                               (range.begin != event.capture.begin || range.end != event.capture.end);
                    });
                    if (contained != container_ranges.end()) {
                        auto const alias = declarator_text.empty()
                                             ? last_identifier(normalize(text.substr(start, event.capture.end - start)))
                                             : last_identifier(declarator_text);
                        auto const prefix = normalize(text.substr(start, contained->body_begin - start));
                        sym.kind          = "typedef";
                        sym.name          = alias;
                        sym.signature     = prefix;
                        if (!alias.empty()) {
                            sym.signature.push_back(' ');
                            sym.signature += alias;
                        }
                        sym.end_line = line_of_end(event.capture.end_point);
                        attach_doc(sym);
                        result.symbols.push_back(std::move(sym));
                        continue;
                    }
                }

                if (type == "access_specifier") {
                    sym.signature = normalize(text.substr(start, event.capture.end - start));
                    sym.end_line  = line_of_end(event.capture.end_point);
                    classify_tree_symbol(sym, type, sym.signature, declarator_type, declarator_text);
                    result.symbols.push_back(std::move(sym));
                    continue;
                }

                if (type == "enum_specifier") {
                    std::uint32_t end = event.capture.end;
                    while (end < text.size() && std::isspace(static_cast<std::uint8_t>(text.at(end))) != 0) {
                        ++end;
                    }
                    if (end < text.size() && text.at(end) == ';') {
                        ++end;
                    }
                    sym.signature = normalize(text.substr(start, end - start));
                    sym.end_line  = line_of_end(event.capture.end_point);
                    for (std::size_t index = event.capture.end; index < end; ++index) {
                        if (text.at(index) == '\n') {
                            ++sym.end_line;
                        }
                    }
                    classify_tree_symbol(sym, type, sym.signature, declarator_type, declarator_text);
                    attach_doc(sym);
                    result.symbols.push_back(std::move(sym));
                    continue;
                }

                bool const    has_body = event.has_body && event.body.end > event.body.begin;
                std::uint32_t sig_end  = has_body ? event.body.begin : event.capture.end;
                if (!has_body && sig_end > start && text.at(sig_end - 1) == ';') {
                    --sig_end;
                }
                sym.signature = normalize(text.substr(start, sig_end - start));
                sym.end_line  = has_body ? line_of_end(event.body.end_point) : line_of_end(event.capture.end_point);
                classify_tree_symbol(sym, type, sym.signature, declarator_type, declarator_text);
                attach_doc(sym);

                bool const container  = sym.container;
                auto const body_end   = event.body.end;
                auto const close_line = has_body ? line_of_end(event.body.end_point) : sym.line;
                result.symbols.push_back(std::move(sym));
                if (container) {
                    stack.push_back(open_container{
                      .symbol_index = result.symbols.size() - 1,
                      .body_end     = body_end,
                      .close_line   = close_line,
                    });
                }
            }
            close_due(std::numeric_limits<std::uint32_t>::max());
            return result;
        }

    } // namespace

    scan_result scan(std::string_view text) {
        if (auto scanned = scan_tree_sitter(text)) {
            return std::move(*scanned);
        }
        return scan_heuristic(text);
    }

    bool is_system_include(std::string_view include_line) {
        std::size_t pos = include_line.find("#include");
        if (pos == std::string_view::npos) {
            return false;
        }
        pos += std::string_view("#include").size();
        while (pos < include_line.size() && std::isspace(static_cast<std::uint8_t>(include_line[pos])) != 0) {
            ++pos;
        }
        return pos < include_line.size() && include_line[pos] == '<';
    }

    std::string render(scan_result const& result, int level) {
        std::string                   out;
        std::vector<std::string_view> local_includes;
        for (auto const& include : result.includes) {
            if (!is_system_include(include)) {
                local_includes.push_back(include);
            }
        }
        if (!local_includes.empty()) {
            std::size_t const cap  = level >= 3 ? 20 : local_includes.size();
            std::size_t const keep = std::min(cap, local_includes.size());
            for (std::size_t i = 0; i < keep; ++i) {
                out += local_includes[i];
                out.push_back('\n');
            }
            if (keep < local_includes.size()) {
                out += "// … " + std::to_string(local_includes.size() - keep) + " more includes\n";
            }
            out.push_back('\n');
        }
        if (level <= 2 && !result.macros.empty()) {
            for (auto const& macro : result.macros) {
                out += macro;
                out.push_back('\n');
            }
            out.push_back('\n');
        }
        for (auto const& sym : result.symbols) {
            std::string const indent(sym.depth * 2, ' ');
            if (sym.close) {
                out += indent + "}\n";
                continue;
            }
            if (level <= 1 && !sym.doc.empty()) {
                for (auto const& line : text::split_lines(sym.doc)) {
                    out += indent;
                    if (line.empty()) {
                        out += "//";
                    } else {
                        out += "// ";
                        out += line;
                    }
                    out.push_back('\n');
                }
            }
            std::string line = indent + sym.signature;
            if (sym.container) {
                line += " {";
            } else if (sym.has_body) {
                line += " { … }";
            } else if (!sym.verbatim) {
                line += sym.kind == "access" ? ":" : ";";
            }
            out += line;
            out.push_back('\n');
        }
        return out;
    }

} // namespace dana::compress::cpp
