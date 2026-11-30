#pragma once

// High-level LSP operations. Each one opens/syncs the document when it needs to,
// issues the protocol request and returns the raw LSP result. The prompts format
// it; the broker forwards it.

#include "client.hpp"
#include "edit.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dana::lsp {

    struct [[nodiscard]] symbol_info {
        std::string           name;
        std::string           container;
        int                   kind = 0;
        std::filesystem::path path;
        text_range            range;
    };

    // Flatten a `workspace/symbol` or `textDocument/documentSymbol` result.
    [[nodiscard]] std::vector<symbol_info> collect_symbols(json const&                  result,
                                                           std::filesystem::path const& fallback_path = {});

    [[nodiscard]] std::string_view symbol_kind_name(int kind);

    [[nodiscard]] json workspace_symbols(client& c, std::string_view query, std::string& error);

    [[nodiscard]] json
    document_symbols(client& c, std::filesystem::path const& path, std::string_view language_id, std::string& error);

    [[nodiscard]] json definition(
      client&                      c,
      std::filesystem::path const& path,
      position                     pos,
      std::string_view             language_id,
      std::string&                 error);

    [[nodiscard]] json references(
      client&                      c,
      std::filesystem::path const& path,
      position                     pos,
      bool                         include_declaration,
      std::string_view             language_id,
      std::string&                 error);

    [[nodiscard]] json rename(
      client&                      c,
      std::filesystem::path const& path,
      position                     pos,
      std::string_view             new_name,
      std::string_view             language_id,
      std::string&                 error);

    [[nodiscard]] json
    hover(client& c, std::filesystem::path const& path, position pos, std::string_view language_id, std::string& error);

    [[nodiscard]] json diagnostics(
      client&                      c,
      std::filesystem::path const& path,
      std::string_view             language_id,
      std::chrono::milliseconds    timeout,
      std::string&                 error);

    // Resolve `--symbol NAME` to the first workspace symbol with a file location.
    [[nodiscard]] std::optional<location> find_symbol_location(client& c, std::string_view name, std::string& error);

    // The locations in a `definition`/`references` result (Location,
    // LocationLink, or an array of either).
    [[nodiscard]] std::vector<location> collect_locations(json const& result);

    // Dispatch a broker-style operation against a live client. Shared by the
    // one-shot path and the broker so both understand the same method names.
    [[nodiscard]] json execute_operation(client& c, std::string_view method, json const& params, std::string& error);

} // namespace dana::lsp
