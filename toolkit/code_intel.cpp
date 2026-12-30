#include "code_intel.hpp"

#include "../syntax/parser.hpp"
#include "symbol_index.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace dana::toolkit {

    namespace {

        [[nodiscard]] std::string read_file(std::filesystem::path const& path) {
            std::ifstream file(path, std::ios::binary);
            if (!file) {
                return {};
            }
            return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        }

        [[nodiscard]] bool is_word_char(char character) noexcept {
            return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                   (character >= '0' && character <= '9') || character == '_';
        }

        [[nodiscard]] std::size_t column_for_offset(std::string_view text, std::size_t offset) noexcept {
            auto const limit = std::min(offset, text.size());
            if (limit == 0) {
                return 1;
            }
            auto const start = text.rfind('\n', limit - 1);
            return start == std::string_view::npos ? limit + 1 : limit - start;
        }

        struct [[nodiscard]] line_column {
            std::size_t line   = 1;
            std::size_t column = 1;
        };

        [[nodiscard]] line_column line_column_for_offset(std::string_view text, std::size_t offset) noexcept {
            auto const  limit = std::min(offset, text.size());
            line_column result;
            for (char const character : text.substr(0, limit)) {
                if (character == '\n') {
                    ++result.line;
                    result.column = 1;
                } else {
                    ++result.column;
                }
            }
            return result;
        }

        [[nodiscard]] std::string relative_to_root(std::filesystem::path const& root,
                                                   std::filesystem::path const& path) {
            std::error_code error_code;
            auto const      canonical_root = std::filesystem::weakly_canonical(root, error_code);
            if (error_code) {
                return path.generic_string();
            }
            auto const absolute = path.is_absolute() ? path : std::filesystem::absolute(path, error_code);
            if (error_code) {
                return path.generic_string();
            }
            auto const canonical = std::filesystem::weakly_canonical(absolute, error_code);
            if (error_code) {
                return path.generic_string();
            }
            auto const relative = canonical.lexically_relative(canonical_root);
            if (relative.empty() || relative.native().starts_with("..")) {
                return path.generic_string();
            }
            return relative.generic_string();
        }

        [[nodiscard]] std::filesystem::path indexed_path(std::filesystem::path const& root, std::string const& path) {
            if (root.empty()) {
                return path;
            }
            return root / path;
        }

        [[nodiscard]] std::string container_of(symbol_entry const& entry) {
            if (entry.qualified_name.empty()) {
                return {};
            }
            auto const pos = entry.qualified_name.rfind("::");
            return pos == std::string_view::npos ? std::string{} : entry.qualified_name.substr(0, pos);
        }

        [[nodiscard]] code_symbol to_code_symbol(std::filesystem::path const& root, symbol_entry const& entry) {
            return code_symbol{
              .name       = entry.name,
              .container  = container_of(entry),
              .signature  = entry.signature,
              .path       = indexed_path(root, entry.path),
              .line       = entry.line,
              .column     = entry.column,
              .end_line   = entry.end_line == 0 ? entry.line : entry.end_line,
              .end_column = entry.end_column,
              .kind       = entry.kind,
            };
        }

        [[nodiscard]] code_location to_code_location(std::filesystem::path const& root, symbol_entry const& entry) {
            std::size_t column     = entry.column;
            std::size_t end_column = entry.end_column;
            if (column == 0 || end_column == 0) {
                auto const content = read_file(root / entry.path);
                if (!content.empty()) {
                    std::size_t current = 1;
                    std::size_t start   = 0;
                    while (current < entry.line && start < content.size()) {
                        auto const newline = content.find('\n', start);
                        if (newline == std::string::npos) {
                            break;
                        }
                        start = newline + 1;
                        ++current;
                    }
                    if (current == entry.line && start < content.size()) {
                        auto const newline = content.find('\n', start);
                        auto const end     = newline == std::string::npos ? content.size() : newline;
                        auto const pos     = std::string_view(content).substr(start, end - start).find(entry.name);
                        if (pos != std::string_view::npos) {
                            column     = pos + 1;
                            end_column = column + entry.name.size();
                        }
                    }
                }
            }
            return code_location{
              .path       = indexed_path(root, entry.path),
              .line       = entry.line,
              .column     = column,
              .end_line   = entry.end_line == 0 ? entry.line : entry.end_line,
              .end_column = end_column,
            };
        }

    } // namespace

    std::vector<code_symbol> document_outline(std::filesystem::path const& path) {
        auto const language = syntax::language_id_for_path(path.generic_string());
        if (language == syntax::language_id::none) {
            return {};
        }
        auto content = read_file(path);
        if (content.empty()) {
            return {};
        }
        auto doc = syntax::document::parse_owned(syntax::language_name(language), std::move(content));
        if (!doc.has_value()) {
            return {};
        }

        std::vector<code_symbol> result;
        auto const               text = doc->text();
        syntax::for_each_symbol(*doc, [&](syntax::symbol const& item) {
            auto const name = item.name(text);
            if (name.empty()) {
                return;
            }
            auto const column    = column_for_offset(text, item.name_begin);
            auto const end_line  = item.end_line == 0 ? item.start_line : item.end_line;
            auto const duplicate = std::ranges::any_of(result, [&](code_symbol const& existing) {
                return existing.name == name && existing.line == item.start_line && existing.column == column;
            });
            if (duplicate) {
                return;
            }
            result.push_back(code_symbol{
              .name       = std::string(name),
              .container  = {},
              .signature  = std::string(item.signature(text)),
              .path       = path,
              .line       = item.start_line,
              .column     = column,
              .end_line   = end_line,
              .end_column = column + name.size(),
              .kind       = item.kind,
            });
        });
        return result;
    }

    std::vector<code_symbol>
    workspace_symbols(std::filesystem::path const& root, std::string_view query, std::size_t limit) {
        std::vector<code_symbol> result;
        for (auto const& entry : symbol_index(root)) {
            if (!query.empty() && !std::string_view(entry.name).contains(query) &&
                !std::string_view(entry.qualified_name).contains(query))
            {
                continue;
            }
            result.push_back(to_code_symbol(root, entry));
            if (limit != 0 && result.size() >= limit) {
                break;
            }
        }
        return result;
    }

    std::vector<code_location> definitions(std::string_view name, std::filesystem::path const& root) {
        if (name.empty()) {
            return {};
        }
        std::vector<code_location> result;
        for (auto const& entry : find_symbols(name, root)) {
            result.push_back(to_code_location(root, entry));
        }
        return result;
    }

    std::string_view identifier_at(std::string_view text, std::size_t byte_offset) noexcept {
        if (text.empty()) {
            return {};
        }
        std::size_t offset = std::min(byte_offset, text.size());
        if (offset == text.size() || !is_word_char(text.substr(offset).front())) {
            if (offset == 0 || !is_word_char(text.substr(offset - 1).front())) {
                return {};
            }
            --offset;
        }
        std::size_t begin = offset;
        while (begin > 0 && is_word_char(text.substr(begin - 1).front())) {
            --begin;
        }
        std::size_t end = offset;
        while (end < text.size() && is_word_char(text.substr(end).front())) {
            ++end;
        }
        return text.substr(begin, end - begin);
    }

    std::vector<code_location>
    references(std::string_view name, std::filesystem::path const& root, bool include_declaration) {
        if (name.empty()) {
            return {};
        }
        std::vector<code_location> result;
        for (auto const& ref : find_references(name, root, include_declaration)) {
            result.push_back(code_location{
              .path       = indexed_path(root, ref.path),
              .line       = ref.line,
              .column     = ref.column,
              .end_line   = ref.end_line,
              .end_column = ref.end_column,
            });
        }
        return result;
    }

    std::optional<code_symbol>
    hover_at(std::filesystem::path const& path, std::size_t byte_offset, std::filesystem::path const& root) {
        auto const content = read_file(path);
        if (content.empty()) {
            return std::nullopt;
        }
        auto const identifier = identifier_at(content, byte_offset);
        if (identifier.empty()) {
            return std::nullopt;
        }

        auto const position = line_column_for_offset(content, byte_offset);
        auto const relative = relative_to_root(root, path);
        auto const matches  = find_symbols(identifier, root);
        if (!matches.empty()) {
            for (auto const& match : matches) {
                if (match.path != relative) {
                    continue;
                }
                auto const end = match.end_line == 0 ? match.line : match.end_line;
                if (position.line >= match.line && position.line <= end) {
                    return to_code_symbol(root, match);
                }
            }
            for (auto const& match : matches) {
                if (match.path == relative) {
                    return to_code_symbol(root, match);
                }
            }
            return to_code_symbol(root, matches.front());
        }

        auto const&         entries = symbol_index(root);
        symbol_entry const* best    = nullptr;
        for (auto const& entry : entries) {
            if (entry.path != relative || entry.line == 0) {
                continue;
            }
            auto const end = entry.end_line == 0 ? entry.line : entry.end_line;
            if (position.line < entry.line || position.line > end) {
                continue;
            }
            if (best == nullptr ||
                (end - entry.line) < (best->end_line == 0 ? best->line : best->end_line) - best->line ||
                (entry.name == identifier && best->name != identifier))
            {
                best = &entry;
            }
        }
        if (best != nullptr) {
            return to_code_symbol(root, *best);
        }
        return std::nullopt;
    }

    std::optional<code_symbol> hover_symbol(std::string_view name, std::filesystem::path const& root) {
        if (name.empty()) {
            return std::nullopt;
        }
        auto const matches = find_symbols(name, root);
        if (matches.empty()) {
            return std::nullopt;
        }
        return to_code_symbol(root, matches.front());
    }

    std::vector<code_diagnostic> syntax_diagnostics(std::filesystem::path const& path) {
        auto content = read_file(path);
        if (content.empty()) {
            return {};
        }
        return syntax_diagnostics(path.generic_string(), content);
    }

    std::vector<code_diagnostic> syntax_diagnostics(std::string_view path, std::string_view content) {
        auto const language = syntax::language_id_for_path(path);
        if (language == syntax::language_id::none || content.empty()) {
            return {};
        }
        auto doc = syntax::document::parse_owned(syntax::language_name(language), std::string{content});
        if (!doc.has_value()) {
            return {};
        }

        std::filesystem::path const  diagnostic_path{path};
        std::vector<code_diagnostic> result;
        doc->for_each_error([&](syntax::syntax_error const& error) {
            std::string message = "syntax error";
            if (error.missing) {
                message =
                  error.node_type.empty() ? std::string("missing token") : std::format("missing {}", error.node_type);
            }
            result.push_back(code_diagnostic{
              .path       = diagnostic_path,
              .line       = static_cast<std::size_t>(error.start.row) + 1,
              .column     = static_cast<std::size_t>(error.start.column) + 1,
              .end_line   = static_cast<std::size_t>(error.end_point.row) + 1,
              .end_column = static_cast<std::size_t>(error.end_point.column) + 1,
              .severity   = "error",
              .message    = std::move(message),
              .source     = "tree-sitter",
            });
        });
        return result;
    }

    std::vector<code_diagnostic>
    introduced_syntax_errors(std::string_view path, std::string_view before, std::string_view after) {
        auto const before_errors = syntax_diagnostics(path, before);
        auto       after_errors  = syntax_diagnostics(path, after);
        if (after_errors.size() <= before_errors.size()) {
            return {};
        }
        return after_errors;
    }

    std::string format_syntax_diagnostics(std::span<code_diagnostic const> diagnostics, std::size_t limit) {
        std::string out;
        auto const  count = std::min(diagnostics.size(), limit);
        for (std::size_t index = 0; index < count; ++index) {
            auto const& diagnostic  = diagnostics[index];
            out                    += diagnostic.path.generic_string();
            out                    += ':';
            out                    += std::to_string(diagnostic.line);
            out                    += ':';
            out                    += std::to_string(diagnostic.column);
            out                    += ": ";
            out                    += diagnostic.message;
            out                    += '\n';
        }
        if (diagnostics.size() > count) {
            out += std::format("... and {} more\n", diagnostics.size() - count);
        }
        return out;
    }

} // namespace dana::toolkit
