#pragma once

// LSP positions, TextEdit application and WorkspaceEdit handling.
//
// Positions are 0-based line/character, as the protocol defines them. The
// character unit follows the negotiated position encoding (`utf-8`, `utf-16` or
// `utf-32`); `utf-16` is the protocol default.

#include "protocol.hpp"

#include <cstddef>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::lsp {

    struct [[nodiscard]] position {
        std::size_t line      = 0;
        std::size_t character = 0;
    };

    struct [[nodiscard]] text_range {
        position start;
        position end;
    };

    struct [[nodiscard]] text_edit {
        text_range  range;
        std::string new_text;
    };

    struct [[nodiscard]] location {
        std::filesystem::path path;
        text_range            range;
    };

    struct [[nodiscard]] workspace_operation {
        enum class [[nodiscard]] kind : std::uint8_t {
            text_edits,
            create,
            rename,
            delete_file,
        };

        kind                   type = kind::text_edits;
        std::filesystem::path  path;
        std::filesystem::path  new_path;
        std::optional<int>     version;
        std::vector<text_edit> edits;
    };

    [[nodiscard]] std::size_t offset_for_position(std::string_view text, position pos, std::string_view encoding);
    [[nodiscard]] position    position_for_offset(std::string_view text, std::size_t offset, std::string_view encoding);

    [[nodiscard]] bool apply_text_edits(
      std::string_view              original,
      std::vector<text_edit> const& edits,
      std::string_view              encoding,
      std::string&                  result,
      std::string&                  error);

    [[nodiscard]] bool
    parse_workspace_edit(json const& edit, std::vector<workspace_operation>& out, std::string& error);

    // Apply (or preview with `dry_run`) the workspace edit. `diff` receives a
    // unified diff per changed file. `applied` says whether anything changed.
    [[nodiscard]] bool apply_workspace_edit(
      json const&      edit,
      std::string_view encoding,
      bool             dry_run,
      std::string&     diff,
      bool&            applied,
      std::string&     error);

    [[nodiscard]] std::string
    unified_diff(std::filesystem::path const& path, std::string_view before, std::string_view after);

    [[nodiscard]] std::string read_text_file(std::filesystem::path const& path);

    [[nodiscard]] bool
    write_file_atomically(std::filesystem::path const& path, std::string_view content, std::string& error);

} // namespace dana::lsp
