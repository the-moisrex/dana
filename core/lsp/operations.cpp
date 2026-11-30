#include "operations.hpp"

#include "uri.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::lsp {

    namespace {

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

        [[nodiscard]] std::filesystem::path location_path(json const& value) {
            if (!value.is_object() || !value.contains("uri") || !value.at("uri").is_string()) {
                return {};
            }
            return uri_to_path(value.at("uri").get<std::string>()).value_or(std::filesystem::path{});
        }

        void flatten_symbols(json const&                  value,
                             std::string_view             container,
                             std::filesystem::path const& fallback_path,
                             std::vector<symbol_info>&    out) {
            if (value.is_array()) {
                for (auto const& item : value) {
                    flatten_symbols(item, container, fallback_path, out);
                }
                return;
            }
            if (!value.is_object()) {
                return;
            }

            symbol_info info;
            info.name      = value.value("name", std::string{});
            info.container = std::string(container);
            info.kind      = value.value("kind", 0);

            if (value.contains("location")) {
                auto const& location = value.at("location");
                info.path            = location_path(location);
                if (location.is_object()) {
                    (void) parse_range(location.value("range", json::object()), info.range);
                }
            } else {
                info.path = fallback_path;
                if (value.contains("selectionRange")) {
                    (void) parse_range(value.at("selectionRange"), info.range);
                } else if (value.contains("range")) {
                    (void) parse_range(value.at("range"), info.range);
                }
            }

            auto const name = info.name;
            if (!name.empty()) {
                out.push_back(std::move(info));
            }

            if (value.contains("children") && value.at("children").is_array()) {
                flatten_symbols(value.at("children"), name, fallback_path, out);
            }
        }

        [[nodiscard]] json position_json(position pos) {
            return {
              {     "line",      pos.line},
              {"character", pos.character}
            };
        }

    } // namespace

    std::string_view symbol_kind_name(int kind) {
        switch (kind) {
            case 1: return "file";
            case 2: return "module";
            case 3: return "namespace";
            case 4: return "package";
            case 5: return "class";
            case 6: return "method";
            case 7: return "property";
            case 8: return "field";
            case 9: return "constructor";
            case 10: return "enum";
            case 11: return "interface";
            case 12: return "function";
            case 13: return "variable";
            case 14: return "constant";
            case 15: return "string";
            case 16: return "number";
            case 17: return "boolean";
            case 18: return "array";
            case 19: return "object";
            case 20: return "key";
            case 21: return "null";
            case 22: return "enum-member";
            case 23: return "struct";
            case 24: return "event";
            case 25: return "operator";
            case 26: return "type-parameter";
            default: return "symbol";
        }
    }

    std::vector<symbol_info> collect_symbols(json const& result, std::filesystem::path const& fallback_path) {
        std::vector<symbol_info> out;
        flatten_symbols(result, {}, fallback_path, out);
        return out;
    }

    json workspace_symbols(client& c, std::string_view query, std::string& error) {
        return c.request("workspace/symbol",
                         {
                           {"query", std::string(query)}
        },
                         error);
    }

    json
    document_symbols(client& c, std::filesystem::path const& path, std::string_view language_id, std::string& error) {
        if (!c.open_document(path, language_id, error)) {
            return json{};
        }
        return c.request("textDocument/documentSymbol",
                         {
                           {"textDocument", {{"uri", path_to_uri(path)}}}
        },
                         error);
    }

    json definition(client&                      c,
                    std::filesystem::path const& path,
                    position                     pos,
                    std::string_view             language_id,
                    std::string&                 error) {
        if (!c.open_document(path, language_id, error)) {
            return json{};
        }
        return c.request(
          "textDocument/definition",
          {
            {"textDocument", {{"uri", path_to_uri(path)}}},
            {    "position",           position_json(pos)},
        },
          error);
    }

    json references(
      client&                      c,
      std::filesystem::path const& path,
      position                     pos,
      bool                         include_declaration,
      std::string_view             language_id,
      std::string&                 error) {
        if (!c.open_document(path, language_id, error)) {
            return json{};
        }
        return c.request(
          "textDocument/references",
          {
            {"textDocument",                  {{"uri", path_to_uri(path)}}},
            {    "position",                            position_json(pos)},
            {     "context", {{"includeDeclaration", include_declaration}}},
        },
          error);
    }

    json rename(client&                      c,
                std::filesystem::path const& path,
                position                     pos,
                std::string_view             new_name,
                std::string_view             language_id,
                std::string&                 error) {
        if (!c.open_document(path, language_id, error)) {
            return json{};
        }
        return c.request(
          "textDocument/rename",
          {
            {"textDocument", {{"uri", path_to_uri(path)}}},
            {    "position",           position_json(pos)},
            {     "newName",        std::string(new_name)},
        },
          error);
    }

    json hover(client&                      c,
               std::filesystem::path const& path,
               position                     pos,
               std::string_view             language_id,
               std::string&                 error) {
        if (!c.open_document(path, language_id, error)) {
            return json{};
        }
        return c.request(
          "textDocument/hover",
          {
            {"textDocument", {{"uri", path_to_uri(path)}}},
            {    "position",           position_json(pos)},
        },
          error);
    }

    json diagnostics(
      client&                      c,
      std::filesystem::path const& path,
      std::string_view             language_id,
      std::chrono::milliseconds    timeout,
      std::string&                 error) {
        if (!c.open_document(path, language_id, error)) {
            return json{};
        }

        // Prefer the push model: the server publishes after didOpen. If it does
        // not within the deadline, try the pull model when it is advertised.
        json out;
        if (!c.wait_diagnostics(path, timeout, out, error)) {
            return json{};
        }
        if (!out.empty()) {
            return out;
        }

        auto const& caps = c.capabilities();
        if (caps.contains("diagnosticProvider")) {
            auto pulled = c.request(
              "textDocument/diagnostic",
              {
                {"textDocument", {{"uri", path_to_uri(path)}}}
            },
              error);
            if (!error.empty()) {
                error.clear();
                return out;
            }
            if (pulled.is_object() && pulled.contains("items")) {
                return pulled.at("items");
            }
        }
        return out;
    }

    std::optional<location> find_symbol_location(client& c, std::string_view name, std::string& error) {
        auto const result = workspace_symbols(c, name, error);
        if (!error.empty()) {
            return std::nullopt;
        }
        auto const symbols = collect_symbols(result);
        for (auto const& symbol : symbols) {
            if (symbol.path.empty()) {
                continue;
            }
            return location{.path = symbol.path, .range = symbol.range};
        }
        return std::nullopt;
    }

    namespace {

        [[nodiscard]] std::filesystem::path param_path(json const& params) {
            if (!params.contains("path") || !params.at("path").is_string()) {
                return {};
            }
            return std::filesystem::path(params.at("path").get<std::string>());
        }

        [[nodiscard]] position param_position(json const& params) {
            position pos;
            if (params.contains("line") && params.at("line").is_number_unsigned()) {
                pos.line = params.at("line").get<std::size_t>();
            }
            if (params.contains("character") && params.at("character").is_number_unsigned()) {
                pos.character = params.at("character").get<std::size_t>();
            }
            return pos;
        }

        [[nodiscard]] std::string param_language(json const& params) {
            return params.value("language_id", std::string{"plaintext"});
        }

    } // namespace

    json execute_operation(client& c, std::string_view method, json const& params, std::string& error) {
        auto const path     = param_path(params);
        auto const language = param_language(params);

        if (method == "symbols") {
            return workspace_symbols(c, params.value("query", std::string{}), error);
        }
        if (method == "documentSymbols") {
            return document_symbols(c, path, language, error);
        }
        if (method == "definition") {
            return definition(c, path, param_position(params), language, error);
        }
        if (method == "references") {
            return references(
              c,
              path,
              param_position(params),
              params.value("include_declaration", false),
              language,
              error);
        }
        if (method == "rename") {
            return rename(c, path, param_position(params), params.value("new_name", std::string{}), language, error);
        }
        if (method == "hover") {
            return hover(c, path, param_position(params), language, error);
        }
        if (method == "diagnostics") {
            auto const timeout_ms = params.value("timeout_ms", 5000);
            return diagnostics(c, path, language, std::chrono::milliseconds(timeout_ms), error);
        }
        if (method == "request") {
            return c.request(params.value("method", std::string{}), params.value("params", json::object()), error);
        }
        if (method == "open") {
            if (!c.open_document(path, language, error)) {
                return json{};
            }
            return json{
              {"opened", true}
            };
        }
        if (method == "sync") {
            if (!c.sync_document(path, error)) {
                return json{};
            }
            return json{
              {"synced", true}
            };
        }

        error = "lsp: unknown operation: " + std::string(method);
        return json{};
    }

    std::vector<location> collect_locations(json const& result) {
        std::vector<location> out;
        auto                  add = [&](json const& value) {
            if (!value.is_object()) {
                return;
            }
            location loc;
            if (value.contains("targetUri")) {
                loc.path = location_path(json{
                  {"uri", value.at("targetUri")}
                });
                if (value.contains("targetSelectionRange")) {
                    (void) parse_range(value.at("targetSelectionRange"), loc.range);
                } else if (value.contains("targetRange")) {
                    (void) parse_range(value.at("targetRange"), loc.range);
                }
            } else {
                loc.path = location_path(value);
                if (value.contains("range")) {
                    (void) parse_range(value.at("range"), loc.range);
                }
            }
            if (!loc.path.empty()) {
                out.push_back(std::move(loc));
            }
        };

        if (result.is_array()) {
            for (auto const& item : result) {
                add(item);
            }
        } else if (result.is_object()) {
            add(result);
        }
        return out;
    }

} // namespace dana::lsp
