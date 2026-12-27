#include "edit.hpp"

#include "../process.hpp"
#include "uri.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>
#include <utility>
#include <vector>

namespace dana::lsp {

    namespace {

        struct decoded {
            char32_t    cp     = 0;
            std::size_t length = 1;
        };

        [[nodiscard]] decoded decode_utf8(std::string_view text, std::size_t pos) {
            auto const lead = static_cast<std::uint8_t>(text[pos]);
            if (lead < 0x80U) {
                return {.cp = lead, .length = 1};
            }
            std::size_t length = 0;
            char32_t    cp     = 0;
            if ((lead & 0xE0U) == 0xC0U) {
                cp     = lead & 0x1FU;
                length = 2;
            } else if ((lead & 0xF0U) == 0xE0U) {
                cp     = lead & 0x0FU;
                length = 3;
            } else if ((lead & 0xF8U) == 0xF0U) {
                cp     = lead & 0x07U;
                length = 4;
            } else {
                return {.cp = lead, .length = 1};
            }
            if (pos + length > text.size()) {
                return {.cp = lead, .length = 1};
            }
            for (std::size_t i = 1; i < length; ++i) {
                auto const continuation = static_cast<std::uint8_t>(text[pos + i]);
                if ((static_cast<unsigned>(continuation) & 0xC0U) != 0x80U) {
                    return {.cp = lead, .length = 1};
                }
                cp = (cp << 6U) | (static_cast<unsigned>(continuation) & 0x3FU);
            }
            return {.cp = cp, .length = length};
        }

        [[nodiscard]] std::size_t utf16_units(char32_t cp) {
            return cp >= 0x1'0000U ? 2 : 1;
        }

        struct line_bounds {
            std::size_t start   = 0;
            std::size_t content = 0; // excludes the line ending
        };

        [[nodiscard]] line_bounds line_at(std::string_view text, std::size_t line) {
            std::size_t start = 0;
            for (std::size_t current = 0; current < line; ++current) {
                auto const newline = text.find('\n', start);
                if (newline == std::string_view::npos) {
                    return {.start = text.size(), .content = text.size()};
                }
                start = newline + 1;
            }
            auto const  newline = text.find('\n', start);
            std::size_t content = newline == std::string_view::npos ? text.size() : newline;
            if (content > start && text[content - 1] == '\r') {
                --content;
            }
            return {.start = start, .content = content};
        }

        [[nodiscard]] std::size_t
        units_between(std::string_view text, std::size_t start, std::size_t end, std::string_view encoding) {
            if (encoding == "utf-8") {
                return end - start;
            }
            if (encoding == "utf-32") {
                std::size_t count = 0;
                for (std::size_t pos = start; pos < end;) {
                    auto const next  = decode_utf8(text, pos);
                    pos             += next.length;
                    ++count;
                }
                return count;
            }
            std::size_t count = 0;
            for (std::size_t pos = start; pos < end;) {
                auto const next = decode_utf8(text, pos);
                if (pos + next.length > end) {
                    break;
                }
                count += utf16_units(next.cp);
                pos   += next.length;
            }
            return count;
        }

        [[nodiscard]] bool parse_position(json const& value, position& out) {
            if (!value.is_object() || !value.contains("line") || !value.contains("character")) {
                return false;
            }
            auto const& line      = value.at("line");
            auto const& character = value.at("character");
            if (!line.is_number_unsigned() || !character.is_number_unsigned()) {
                return false;
            }
            out.line      = line.get<std::size_t>();
            out.character = character.get<std::size_t>();
            return true;
        }

        [[nodiscard]] bool parse_range(json const& value, text_range& out) {
            if (!value.is_object() || !value.contains("start") || !value.contains("end")) {
                return false;
            }
            return parse_position(value.at("start"), out.start) && parse_position(value.at("end"), out.end);
        }

        [[nodiscard]] bool parse_text_edit(json const& value, text_edit& out) {
            if (!value.is_object() || !value.contains("range") || !value.contains("newText")) {
                return false;
            }
            if (!parse_range(value.at("range"), out.range)) {
                return false;
            }
            if (!value.at("newText").is_string()) {
                return false;
            }
            out.new_text = value.at("newText").get<std::string>();
            return true;
        }

        [[nodiscard]] std::filesystem::path uri_path(json const& value, std::string& error) {
            if (!value.is_string()) {
                error = "lsp: edit URI is not a string";
                return {};
            }
            auto path = uri_to_path(value.get<std::string>());
            if (!path) {
                error = "lsp: edit URI is not a file URI: " + value.get<std::string>();
                return {};
            }
            return *path;
        }

        [[nodiscard]] std::filesystem::path unique_temp_path(std::filesystem::path const& directory,
                                                             std::string_view             prefix) {
            static std::atomic<std::uint64_t> counter{0};
            auto const                        stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            return directory /
                   std::format("{}-{}-{}", prefix, static_cast<long>(::getpid()), counter.fetch_add(1) + stamp);
        }

    } // namespace

    std::size_t offset_for_position(std::string_view text, position pos, std::string_view encoding) {
        auto const bounds = line_at(text, pos.line);
        if (bounds.start >= text.size()) {
            return text.size();
        }
        if (encoding == "utf-8") {
            return std::min(bounds.start + pos.character, bounds.content);
        }

        std::size_t offset = bounds.start;
        std::size_t units  = 0;
        while (offset < bounds.content) {
            auto const next = decode_utf8(text, offset);
            auto const add  = (encoding == "utf-32") ? std::size_t{1} : utf16_units(next.cp);
            if (units + add > pos.character) {
                break;
            }
            units  += add;
            offset += next.length;
        }
        return offset;
    }

    position position_for_offset(std::string_view text, std::size_t offset, std::string_view encoding) {
        offset            = std::min(offset, text.size());
        std::size_t line  = 0;
        std::size_t start = 0;
        for (std::size_t pos = 0; pos < offset; ++pos) {
            if (text[pos] == '\n') {
                ++line;
                start = pos + 1;
            }
        }
        auto const content_end = [&] {
            auto const newline = text.find('\n', start);
            auto       end     = newline == std::string_view::npos ? text.size() : newline;
            if (end > start && text[end - 1] == '\r') {
                --end;
            }
            return end;
        }();
        auto const clamped = std::min(offset, content_end);
        return position{.line = line, .character = units_between(text, start, clamped, encoding)};
    }

    bool apply_text_edits(
      std::string_view              original,
      std::vector<text_edit> const& edits,
      std::string_view              encoding,
      std::string&                  result,
      std::string&                  error) {
        struct resolved {
            std::size_t start = 0;
            std::size_t end   = 0;
            std::string text;
        };

        std::vector<resolved> resolved_edits;
        resolved_edits.reserve(edits.size());
        for (auto const& edit : edits) {
            auto const start = offset_for_position(original, edit.range.start, encoding);
            auto const end   = offset_for_position(original, edit.range.end, encoding);
            if (end < start) {
                error = "lsp: edit range ends before it starts";
                return false;
            }
            resolved_edits.push_back({.start = start, .end = end, .text = edit.new_text});
        }

        std::ranges::sort(resolved_edits, [](resolved const& left, resolved const& right) {
            return left.start < right.start;
        });
        for (std::size_t i = 1; i < resolved_edits.size(); ++i) {
            if (resolved_edits[i].start < resolved_edits[i - 1].end) {
                error = "lsp: overlapping edits";
                return false;
            }
        }

        result.assign(original);
        for (auto const& resolved_edit : std::views::reverse(resolved_edits)) {
            result.replace(resolved_edit.start, resolved_edit.end - resolved_edit.start, resolved_edit.text);
        }
        return true;
    }

    bool parse_workspace_edit(json const& edit, std::vector<workspace_operation>& out, std::string& error) {
        out.clear();
        if (!edit.is_object()) {
            error = "lsp: WorkspaceEdit is not an object";
            return false;
        }

        if (edit.contains("changes") && edit.at("changes").is_object()) {
            for (auto const& [uri, edits] : edit.at("changes").items()) {
                workspace_operation operation;
                operation.type = workspace_operation::kind::text_edits;
                operation.path = uri_path(json(uri), error);
                if (!error.empty()) {
                    return false;
                }
                if (!edits.is_array()) {
                    error = "lsp: `changes` entry is not an array";
                    return false;
                }
                for (auto const& value : edits) {
                    text_edit parsed;
                    if (!parse_text_edit(value, parsed)) {
                        error = "lsp: malformed TextEdit";
                        return false;
                    }
                    operation.edits.push_back(std::move(parsed));
                }
                out.push_back(std::move(operation));
            }
        }

        if (edit.contains("documentChanges") && edit.at("documentChanges").is_array()) {
            for (auto const& change : edit.at("documentChanges")) {
                if (!change.is_object()) {
                    error = "lsp: malformed documentChanges entry";
                    return false;
                }
                if (change.contains("kind") && change.at("kind").is_string()) {
                    auto const kind = change.at("kind").get<std::string>();
                    if (kind == "create" || kind == "delete" || kind == "rename") {
                        workspace_operation operation;
                        if (kind == "create") {
                            operation.type = workspace_operation::kind::create;
                        } else if (kind == "rename") {
                            operation.type = workspace_operation::kind::rename;
                        } else {
                            operation.type = workspace_operation::kind::delete_file;
                        }
                        if (kind == "rename") {
                            if (!change.contains("oldUri") || !change.contains("newUri")) {
                                error = "lsp: rename operation needs oldUri and newUri";
                                return false;
                            }
                            operation.path     = uri_path(change.at("oldUri"), error);
                            operation.new_path = uri_path(change.at("newUri"), error);
                        } else {
                            if (!change.contains("uri")) {
                                error = "lsp: create/delete operation needs uri";
                                return false;
                            }
                            operation.path = uri_path(change.at("uri"), error);
                        }
                        if (!error.empty()) {
                            return false;
                        }
                        out.push_back(std::move(operation));
                        continue;
                    }
                }

                if (!change.contains("textDocument") || !change.contains("edits")) {
                    error = "lsp: malformed TextDocumentEdit";
                    return false;
                }
                workspace_operation operation;
                operation.type = workspace_operation::kind::text_edits;
                operation.path = uri_path(change.at("textDocument").at("uri"), error);
                if (!error.empty()) {
                    return false;
                }
                if (change.at("textDocument").contains("version") &&
                    change.at("textDocument").at("version").is_number_integer())
                {
                    operation.version = change.at("textDocument").at("version").get<int>();
                }
                if (!change.at("edits").is_array()) {
                    error = "lsp: TextDocumentEdit.edits is not an array";
                    return false;
                }
                for (auto const& value : change.at("edits")) {
                    text_edit parsed;
                    if (!parse_text_edit(value, parsed)) {
                        error = "lsp: malformed TextEdit";
                        return false;
                    }
                    operation.edits.push_back(std::move(parsed));
                }
                out.push_back(std::move(operation));
            }
        }

        return true;
    }

    bool apply_workspace_edit(
      json const&      edit,
      std::string_view encoding,
      bool             dry_run,
      std::string&     diff,
      bool&            applied,
      std::string&     error) {
        std::vector<workspace_operation> operations;
        if (!parse_workspace_edit(edit, operations, error)) {
            return false;
        }

        // Merge text edits that target the same file: their positions are all
        // relative to the original document, so applying them in separate
        // passes would shift the later ranges.
        std::vector<workspace_operation>             merged;
        std::map<std::filesystem::path, std::size_t> seen;
        for (auto& operation : operations) {
            if (operation.type == workspace_operation::kind::text_edits) {
                if (auto const it = seen.find(operation.path); it != seen.end()) {
                    auto& target = merged[it->second];
                    target.edits.insert(target.edits.end(),
                                        std::make_move_iterator(operation.edits.begin()),
                                        std::make_move_iterator(operation.edits.end()));
                    continue;
                }
                seen.emplace(operation.path, merged.size());
            }
            merged.push_back(std::move(operation));
        }

        applied = false;
        diff.clear();

        for (auto const& operation : merged) {
            switch (operation.type) {
                case workspace_operation::kind::text_edits: {
                    auto const  before = read_text_file(operation.path);
                    std::string after;
                    if (!apply_text_edits(before, operation.edits, encoding, after, error)) {
                        error.insert(0, operation.path.string() + ": ");
                        return false;
                    }
                    if (after == before) {
                        continue;
                    }
                    applied  = true;
                    diff    += unified_diff(operation.path, before, after);
                    if (!dry_run) {
                        if (!write_file_atomically(operation.path, after, error)) {
                            return false;
                        }
                    }
                    break;
                }
                case workspace_operation::kind::create: {
                    std::error_code ec;
                    if (std::filesystem::exists(operation.path, ec)) {
                        continue;
                    }
                    applied = true;
                    if (!dry_run) {
                        if (!write_file_atomically(operation.path, {}, error)) {
                            return false;
                        }
                    } else {
                        diff +=
                          std::format("--- /dev/null\n+++ b/{}\n@@ -0,0 +0,0 @@\n", operation.path.generic_string());
                    }
                    break;
                }
                case workspace_operation::kind::rename: {
                    applied = true;
                    if (!dry_run) {
                        std::error_code ec;
                        std::filesystem::rename(operation.path, operation.new_path, ec);
                        if (ec) {
                            error = std::format("lsp: cannot rename {} to {}: {}",
                                                operation.path.string(),
                                                operation.new_path.string(),
                                                ec.message());
                            return false;
                        }
                    }
                    break;
                }
                case workspace_operation::kind::delete_file: {
                    applied = true;
                    if (!dry_run) {
                        std::error_code ec;
                        std::filesystem::remove(operation.path, ec);
                        if (ec) {
                            error = std::format("lsp: cannot delete {}: {}", operation.path.string(), ec.message());
                            return false;
                        }
                    }
                    break;
                }
            }
        }
        return true;
    }

    std::string unified_diff(std::filesystem::path const& path, std::string_view before, std::string_view after) {
        auto const      directory = unique_temp_path(std::filesystem::temp_directory_path(), "dana-lsp-diff");
        std::error_code ec;
        if (!std::filesystem::create_directory(directory, ec)) {
            return {};
        }

        struct cleanup {
            std::filesystem::path const* directory;

            explicit cleanup(std::filesystem::path const* dir) : directory(dir) {}

            cleanup(cleanup const&)            = delete;
            cleanup& operator=(cleanup const&) = delete;
            cleanup(cleanup&&)                 = delete;
            cleanup& operator=(cleanup&&)      = delete;

            ~cleanup() {
                std::error_code ignored;
                std::filesystem::remove_all(*directory, ignored);
            }
        } const guard{&directory};

        auto const old_file = directory / "old";
        auto const new_file = directory / "new";
        {
            std::ofstream old_stream(old_file, std::ios::binary);
            std::ofstream new_stream(new_file, std::ios::binary);
            if (!old_stream || !new_stream) {
                return {};
            }
            old_stream.write(before.data(), static_cast<std::streamsize>(before.size()));
            new_stream.write(after.data(), static_cast<std::streamsize>(after.size()));
        }

        std::array<std::string, 4> const args{
          "lsp-diff",
          old_file.string(),
          new_file.string(),
          path.generic_string(),
        };
        auto const result = process::run_script(
          R"(diff -u --label "a/${3#/}" --label "b/${3#/}" -- "$1" "$2")",
          args,
          {},
          std::chrono::seconds{10});
        return result.stdout_data;
    }

    std::string read_text_file(std::filesystem::path const& path) {
        std::ifstream file(path, std::ios::binary);
        if (!file) {
            return {};
        }
        return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    }

    bool write_file_atomically(std::filesystem::path const& path, std::string_view content, std::string& error) {
        std::error_code ec;
        auto const      destination = std::filesystem::absolute(path, ec);
        auto const      target      = ec ? path : destination;

        auto const permissions = [&] {
            std::error_code permission_error;
            auto const      status = std::filesystem::status(target, permission_error);
            return permission_error ? std::filesystem::perms::unknown : status.permissions();
        }();

        auto const temporary = unique_temp_path(target.parent_path(), "." + target.filename().string() + ".dana-lsp");
        {
            std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
            if (!output) {
                error = std::format("lsp: cannot write {}", target.string());
                return false;
            }
            output.write(content.data(), static_cast<std::streamsize>(content.size()));
            output.flush();
            if (!output) {
                error = std::format("lsp: failed writing {}", target.string());
                std::filesystem::remove(temporary, ec);
                return false;
            }
        }

        if (permissions != std::filesystem::perms::unknown) {
            std::filesystem::permissions(temporary, permissions, std::filesystem::perm_options::replace, ec);
        }

        std::filesystem::rename(temporary, target, ec);
        if (ec) {
            error = std::format("lsp: cannot replace {}: {}", target.string(), ec.message());
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            return false;
        }
        return true;
    }

} // namespace dana::lsp
