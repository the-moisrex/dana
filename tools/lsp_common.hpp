#pragma once

// Shared parsing, server resolution and output formatting for the `lsp.*`
// prompts. Every prompt parses the common flags here, resolves the server and
// root once, and then issues one broker-style operation.

#include "../core/fs.hpp"
#include "../core/lsp/broker_client.hpp"
#include "../core/lsp/config.hpp"
#include "../core/lsp/edit.hpp"
#include "../core/lsp/operations.hpp"
#include "../core/lsp/session.hpp"
#include "../core/lsp/uri.hpp"
#include "../core/strings.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/file_scope.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"
#include "../toolkit/code_intel.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace dana {

    using nlohmann::json;

} // namespace dana

namespace dana::lsp_prompt {

    enum class [[nodiscard]] fallback_mode : std::uint8_t {
        auto_,
        off,
        force,
    };

    struct [[nodiscard]] common {
        std::optional<std::string>           server;
        std::string                          lang;
        std::optional<std::filesystem::path> config;
        std::chrono::milliseconds            timeout{30'000};
        fallback_mode                        fallback  = fallback_mode::auto_;
        bool                                 verbose   = false;
        bool                                 no_broker = false;
        bool                                 json      = false;
        std::vector<std::string_view>        rest;
    };

    // Raised when a configured server cannot be started or connected to, as
    // opposed to a protocol/request failure. Only this error triggers fallback.
    struct [[nodiscard]] server_unavailable_error : soft_error {
        explicit server_unavailable_error(std::string message) : soft_error(std::move(message)) {}
    };

    [[nodiscard]] inline common parse_common(text::string_views args) {
        common out;
        for (std::size_t i = 0; i < args.size(); ++i) {
            auto const arg  = args[i];
            auto const next = [&] -> std::string_view {
                return i + 1 < args.size() ? args[++i] : std::string_view{};
            };
            if (arg == "--server") {
                out.server = std::string(next());
            } else if (arg == "--lang") {
                out.lang = std::string(next());
            } else if (arg == "--config") {
                out.config = std::filesystem::path(std::string(next()));
            } else if (arg == "--fallback") {
                auto const value = next();
                if (value == "auto") {
                    out.fallback = fallback_mode::auto_;
                } else if (value == "off") {
                    out.fallback = fallback_mode::off;
                } else if (value == "force") {
                    out.fallback = fallback_mode::force;
                } else {
                    throw usage_error("lsp: --fallback expects auto, off or force\n");
                }
            } else if (arg == "--timeout") {
                auto const text = next();
                try {
                    out.timeout = std::chrono::milliseconds(static_cast<long>(std::stod(std::string(text)) * 1000.0));
                } catch (...) {
                    throw usage_error("lsp: invalid --timeout value\n");
                }
            } else if (arg == "--verbose") {
                out.verbose = true;
            } else if (arg == "--no-broker") {
                out.no_broker = true;
            } else if (arg == "--json") {
                out.json = true;
            } else {
                out.rest.push_back(arg);
            }
        }
        return out;
    }

    struct [[nodiscard]] resolved {
        lsp::config           config;
        lsp::server_config    server;
        std::filesystem::path root;
    };

    struct [[nodiscard]] server_resolution {
        std::optional<resolved> server;
        std::string             reason;
    };

    [[nodiscard]] inline server_resolution try_resolve_server(common const&                opt,
                                                              std::filesystem::path const& file_hint) {
        std::string error;
        auto const  config_root = context.env().git_root.empty() ? context.env().working_dir : context.env().git_root;
        auto        cfg         = lsp::load_config(config_root, opt.config, error);
        if (!error.empty()) {
            throw soft_error(error + "\n");
        }

        std::optional<lsp::server_config> override_server;
        lsp::server_config const*         found = nullptr;
        if (opt.server) {
            override_server = lsp::make_command_override(*opt.server);
            found           = &*override_server;
        } else {
            found = lsp::find_server(cfg, file_hint.string(), opt.lang);
        }
        if (found == nullptr) {
            std::string detail = file_hint.empty() ? "this request" : file_hint.string();
            return server_resolution{
              .server = std::nullopt,
              .reason = std::format("lsp: no language server configured for {} (pass --lang or --server)", detail),
            };
        }

        auto const root =
          lsp::find_root(*found, file_hint.empty() ? context.env().working_dir : file_hint, context.env().git_root);
        return server_resolution{
          .server =
            resolved{
                     .config = std::move(cfg),
                     .server = *found,
                     .root   = root,
                     },
          .reason = {},
        };
    }

    [[nodiscard]] inline resolved resolve_server(common const& opt, std::filesystem::path const& file_hint) {
        auto resolution = try_resolve_server(opt, file_hint);
        if (!resolution.server.has_value()) {
            throw soft_error(resolution.reason + "\n");
        }
        return std::move(*resolution.server);
    }

    [[nodiscard]] inline std::filesystem::path project_root() {
        return context.env().git_root.empty() ? context.env().working_dir : context.env().git_root;
    }

    [[nodiscard]] inline std::filesystem::path absolute_path(std::filesystem::path const& path) {
        if (path.empty() || path.is_absolute()) {
            return path;
        }
        std::error_code error_code;
        auto const      base =
          context.env().working_dir.empty() ? std::filesystem::current_path(error_code) : context.env().working_dir;
        return (base / path).lexically_normal();
    }

    inline void report_fallback(std::string_view tool, std::string_view reason) {
        while (!reason.empty() && (reason.back() == '\n' || reason.back() == '\r')) {
            reason.remove_suffix(1);
        }
        if (reason.empty()) {
            reason = "offline fallback requested";
        }
        auto& out = context.diagnostic_buffer();
        if (!out.empty() && out.back() != '\n') {
            out += '\n';
        }
        out += std::format("{}: {}; using tree-sitter fallback\n", tool, reason);
    }

    [[nodiscard]] inline int lsp_symbol_kind(syntax::symbol_kind kind) noexcept {
        constexpr int kFunction  = 12;
        constexpr int kMethod    = 6;
        constexpr int kClass     = 5;
        constexpr int kStruct    = 23;
        constexpr int kEnum      = 10;
        constexpr int kNamespace = 3;
        constexpr int kModule    = 2;
        constexpr int kInterface = 11;
        constexpr int kType      = 26;
        constexpr int kVariable  = 13;
        constexpr int kConstant  = 14;

        switch (kind) {
            case syntax::symbol_kind::function: return kFunction;
            case syntax::symbol_kind::method: return kMethod;
            case syntax::symbol_kind::class_: return kClass;
            case syntax::symbol_kind::struct_: return kStruct;
            case syntax::symbol_kind::enum_: return kEnum;
            case syntax::symbol_kind::namespace_: return kNamespace;
            case syntax::symbol_kind::module: return kModule;
            case syntax::symbol_kind::interface: return kInterface;
            case syntax::symbol_kind::type: return kType;
            case syntax::symbol_kind::variable: return kVariable;
            case syntax::symbol_kind::constant: return kConstant;
            case syntax::symbol_kind::macro: return kFunction;
            case syntax::symbol_kind::concept_: return kType;
            case syntax::symbol_kind::unknown: return kVariable;
        }
        return kVariable;
    }

    [[nodiscard]] inline lsp::location to_lsp_location(toolkit::code_location const& loc) {
        auto const line     = loc.line == 0 ? std::size_t{0} : loc.line - 1;
        auto const column   = loc.column == 0 ? std::size_t{0} : loc.column - 1;
        auto       end_line = loc.end_line == 0 ? line : loc.end_line - 1;
        auto       end_col  = loc.end_column == 0 ? column : loc.end_column - 1;
        if (end_line < line || (end_line == line && end_col < column)) {
            end_line = line;
            end_col  = column;
        }
        return lsp::location{
          .path = loc.path,
          .range =
            lsp::text_range{
                            .start = lsp::position{.line = line, .character = column},
                            .end   = lsp::position{.line = end_line, .character = end_col},
                            },
        };
    }

    [[nodiscard]] inline lsp::symbol_info to_lsp_symbol(toolkit::code_symbol const& sym) {
        auto const line     = sym.line == 0 ? std::size_t{0} : sym.line - 1;
        auto const column   = sym.column == 0 ? std::size_t{0} : sym.column - 1;
        auto       end_line = sym.end_line == 0 ? line : sym.end_line - 1;
        auto       end_col  = sym.end_column == 0 ? column : sym.end_column - 1;
        if (end_line < line || (end_line == line && end_col < column)) {
            end_line = line;
            end_col  = column;
        }
        return lsp::symbol_info{
          .name      = sym.name,
          .container = sym.container,
          .kind      = lsp_symbol_kind(sym.kind),
          .path      = sym.path,
          .range =
            lsp::text_range{
                            .start = lsp::position{.line = line, .character = column},
                            .end   = lsp::position{.line = end_line, .character = end_col},
                            },
        };
    }

    [[nodiscard]] inline std::string identifier_at_position(std::filesystem::path const& path, lsp::position pos) {
        auto const content = lsp::read_text_file(path);
        if (content.empty()) {
            return {};
        }
        auto const offset = lsp::offset_for_position(content, pos, "utf-8");
        return std::string(toolkit::identifier_at(content, offset));
    }

    [[nodiscard]] inline bool is_unavailable_error(std::string_view error) noexcept {
        return error.contains("closed the connection") || error.contains("server closed") ||
               error.contains("cannot connect") || error.contains("fork failed") || error.contains("failed to start") ||
               error.contains("no transport") || error.contains("transport is closed") ||
               error.contains("cannot locate") || error.contains("empty server command") ||
               error.contains("did not start listening");
    }

    [[nodiscard]] inline std::vector<json>
    run_sequence(common const& opt, resolved const& r, std::vector<std::pair<std::string, json>> const& steps) {
        std::string       error;
        std::vector<json> results;
        results.reserve(steps.size());

        // The broker may have been started from another directory, so every
        // path sent over the socket must be absolute.
        auto const normalize = [&](json params) {
            if (params.is_object() && params.contains("path") && params.at("path").is_string()) {
                std::filesystem::path const path(params.at("path").get<std::string>());
                if (!path.is_absolute()) {
                    std::error_code ec;
                    auto const      base =
                      context.env().working_dir.empty() ? std::filesystem::current_path(ec) : context.env().working_dir;
                    params["path"] = (base / path).lexically_normal().string();
                }
            }
            return params;
        };

        if (!opt.no_broker && r.server.shared) {
            // The broker protocol handles one request per connection, so each
            // step gets its own connection. The broker itself stays alive and
            // keeps the language server and its open documents.
            for (auto const& [method, params] : steps) {
                auto conn =
                  lsp::broker_connection::acquire(r.root, r.server, r.config.idle_seconds, opt.verbose, error);
                if (!conn) {
                    throw server_unavailable_error(error + "\n");
                }
                results.push_back(conn->call(method, normalize(params), error));
                if (!error.empty()) {
                    if (is_unavailable_error(error)) {
                        throw server_unavailable_error(error + "\n");
                    }
                    throw soft_error(error + "\n");
                }
            }
            return results;
        }
        lsp::session_options options;
        options.server  = r.server;
        options.root    = r.root;
        options.timeout = opt.timeout;
        options.verbose = opt.verbose;
        auto client     = lsp::open_client(options, error);
        if (!client) {
            throw server_unavailable_error(error + "\n");
        }
        for (auto const& [method, params] : steps) {
            results.push_back(lsp::execute_operation(*client, method, normalize(params), error));
            if (!error.empty()) {
                client->shutdown();
                if (is_unavailable_error(error)) {
                    throw server_unavailable_error(error + "\n");
                }
                throw soft_error(error + "\n");
            }
        }
        client->shutdown();
        return results;
    }

    [[nodiscard]] inline json run(common const& opt, resolved const& r, std::string_view method, json params) {
        auto results = run_sequence(
          opt,
          r,
          {
            {std::string(method), std::move(params)},
        });
        return results.empty() ? json{} : std::move(results.front());
    }

    [[nodiscard]] inline std::string query_encoding(common const& opt, resolved const& r) {
        std::string error;
        if (!opt.no_broker && r.server.shared) {
            auto conn = lsp::broker_connection::acquire(r.root, r.server, r.config.idle_seconds, opt.verbose, error);
            if (!conn) {
                throw server_unavailable_error(error + "\n");
            }
            auto result = conn->call("encoding", json::object(), error);
            if (!error.empty()) {
                if (is_unavailable_error(error)) {
                    throw server_unavailable_error(error + "\n");
                }
                throw soft_error(error + "\n");
            }
            return result.value("encoding", std::string{"utf-16"});
        }

        lsp::session_options options;
        options.server  = r.server;
        options.root    = r.root;
        options.timeout = opt.timeout;
        options.verbose = opt.verbose;
        auto client     = lsp::open_client(options, error);
        if (!client) {
            throw server_unavailable_error(error + "\n");
        }
        auto const encoding = client->encoding();
        client->shutdown();
        return encoding;
    }

    [[nodiscard]] inline std::string display_path(std::filesystem::path const& path) {
        std::optional<std::filesystem::path> const root =
          context.env().git_root.empty() ? std::nullopt : std::optional<std::filesystem::path>(context.env().git_root);
        return fs::relative_path(path, root).generic_string();
    }

    // Resolve a FILE argument through the chain's `.files.scope`, falling back to
    // the normal resolver. A path that does not exist is returned unchanged.
    [[nodiscard]] inline std::filesystem::path resolve_file(std::filesystem::path const& path) {
        file_filter const filter = file_filter::from(context.prior(), context.env());
        if (auto const resolved = filter.resolve(context.env(), path.string())) {
            return *resolved;
        }
        return path;
    }

    // The explicit files, or the files the chain already mentioned (for example
    // `.read a.cpp .lsp.diagnostics`), minus the chain's exclusions. This mirrors
    // `.clang-tidy`'s selection so the `lsp.*` prompts compose with `.read`.
    [[nodiscard]] inline std::vector<std::filesystem::path> target_files(
      std::vector<std::filesystem::path> const& explicit_files) {
        file_filter const                  filter = file_filter::from(context.prior(), context.env());
        std::vector<std::filesystem::path> files;
        if (!explicit_files.empty()) {
            files.reserve(explicit_files.size());
            for (auto const& path : explicit_files) {
                if (auto const resolved = filter.resolve(context.env(), path.string())) {
                    files.push_back(*resolved);
                } else {
                    files.push_back(path);
                }
            }
        } else {
            for (auto const& key : file_scope(context.prior()).files()) {
                files.emplace_back(key);
            }
        }
        std::erase_if(files, [&](std::filesystem::path const& path) {
            return !filter.selected(path);
        });
        return files;
    }

    // The first file the chain mentioned, if any. Used by the position-based
    // prompts when no FILE positional was given.
    [[nodiscard]] inline std::filesystem::path chain_file() {
        auto const files = target_files({});
        return files.empty() ? std::filesystem::path{} : files.front();
    }

    [[nodiscard]] inline std::string format_location(lsp::location const& loc) {
        return std::format("{}:{}:{}", display_path(loc.path), loc.range.start.line + 1, loc.range.start.character + 1);
    }

    [[nodiscard]] inline std::string format_symbol(lsp::symbol_info const& sym) {
        auto const kind = lsp::symbol_kind_name(sym.kind);
        auto const path = sym.path.empty() ? std::string{"<unknown>"} : display_path(sym.path);
        if (sym.container.empty()) {
            return std::format(
              "{}:{}:{}: {} {}",
              path,
              sym.range.start.line + 1,
              sym.range.start.character + 1,
              kind,
              sym.name);
        }
        return std::format(
          "{}:{}:{}: {} {} [{}]",
          path,
          sym.range.start.line + 1,
          sym.range.start.character + 1,
          kind,
          sym.name,
          sym.container);
    }

    [[nodiscard]] inline json symbol_to_json(lsp::symbol_info const& sym) {
        return json{
          {     "name",                                                  sym.name},
          {     "kind",                           lsp::symbol_kind_name(sym.kind)},
          {  "kind_id",                                                  sym.kind},
          {"container",                                             sym.container},
          {     "path", sym.path.empty() ? std::string{} : display_path(sym.path)},
          {     "line",                                  sym.range.start.line + 1},
          {   "column",                             sym.range.start.character + 1},
        };
    }

    [[nodiscard]] inline json location_to_json(lsp::location const& loc) {
        return json{
          {      "path",        display_path(loc.path)},
          {      "line",      loc.range.start.line + 1},
          {    "column", loc.range.start.character + 1},
          {  "end_line",        loc.range.end.line + 1},
          {"end_column",   loc.range.end.character + 1},
        };
    }

    [[nodiscard]] inline std::string hover_text(json const& result) {
        if (!result.is_object() || !result.contains("contents")) {
            return {};
        }
        auto const& contents = result.at("contents");
        auto const  render   = [](json const& value) -> std::string {
            if (value.is_string()) {
                return value.get<std::string>();
            }
            if (value.is_object()) {
                return value.value("value", std::string{});
            }
            return {};
        };
        if (contents.is_array()) {
            std::string out;
            for (auto const& item : contents) {
                auto const part = render(item);
                if (part.empty()) {
                    continue;
                }
                if (!out.empty()) {
                    out += "\n\n";
                }
                out += part;
            }
            return out;
        }
        return render(contents);
    }

    [[nodiscard]] inline std::string severity_name(int severity) {
        switch (severity) {
            case 1: return "error";
            case 2: return "warning";
            case 3: return "information";
            case 4: return "hint";
            default: return "diagnostic";
        }
    }

    // FILE:LINE:COL, with 1-based line and column. Returns false when the token
    // is a plain path.
    [[nodiscard]] inline bool
    split_file_position(std::string_view text, std::filesystem::path& path, lsp::position& pos) {
        auto const last = text.rfind(':');
        if (last == std::string_view::npos || last == 0) {
            return false;
        }
        auto const second = text.rfind(':', last - 1);
        if (second == std::string_view::npos || second == 0) {
            return false;
        }
        auto const line_text = text.substr(second + 1, last - second - 1);
        auto const col_text  = text.substr(last + 1);
        try {
            auto const line = std::stoul(std::string(line_text));
            auto const col  = std::stoul(std::string(col_text));
            path            = std::filesystem::path(std::string(text.substr(0, second)));
            pos.line        = line == 0 ? 0 : line - 1;
            pos.character   = col == 0 ? 0 : col - 1;
            return true;
        } catch (...) {
            return false;
        }
    }

    struct [[nodiscard]] target {
        std::filesystem::path path;
        lsp::position         pos;
        bool                  has_position = false;
    };

    [[nodiscard]] inline target parse_target(std::vector<std::string_view> const& rest,
                                             std::filesystem::path                fallback = {}) {
        target out;
        for (std::size_t i = 0; i < rest.size(); ++i) {
            auto const arg = rest[i];
            if (arg == "--line" && i + 1 < rest.size()) {
                try {
                    out.pos.line     = std::stoul(std::string(rest[++i]));
                    out.has_position = true;
                } catch (...) {
                    throw usage_error("lsp: invalid --line value\n");
                }
            } else if (arg == "--col" && i + 1 < rest.size()) {
                try {
                    out.pos.character = std::stoul(std::string(rest[++i]));
                    out.has_position  = true;
                } catch (...) {
                    throw usage_error("lsp: invalid --col value\n");
                }
            } else if (out.path.empty()) {
                std::filesystem::path path;
                lsp::position         pos;
                if (split_file_position(arg, path, pos)) {
                    out.path         = std::move(path);
                    out.pos          = pos;
                    out.has_position = true;
                } else {
                    out.path = std::filesystem::path(std::string(arg));
                }
            }
        }
        if (out.path.empty() && !fallback.empty()) {
            out.path = std::move(fallback);
        }
        return out;
    }

    // Ask the language server for `name`, preferring a match in `hint` when the
    // caller supplied a file. Returns nullopt when the server knows no such
    // symbol; protocol/transport failures still throw.
    [[nodiscard]] inline std::optional<target> try_resolve_symbol_target(
      common const&                opt,
      resolved const&              r,
      std::string_view             name,
      std::filesystem::path const& hint = {}) {
        auto const result =
          run(opt,
              r,
              "symbols",
              json{
                {"query", std::string(name)},
        });
        auto const      symbols = lsp::collect_symbols(result);
        std::error_code error_code;
        auto const      hint_path =
          hint.empty() ? std::filesystem::path{} : std::filesystem::weakly_canonical(absolute_path(hint), error_code);
        std::optional<target> fallback_choice;
        for (auto const& symbol : symbols) {
            if (symbol.path.empty()) {
                continue;
            }
            target candidate{.path = symbol.path, .pos = symbol.range.start, .has_position = true};
            if (hint_path.empty()) {
                return candidate;
            }
            std::error_code path_error;
            auto const      path = std::filesystem::weakly_canonical(symbol.path, path_error);
            if (!path_error && path == hint_path) {
                return candidate;
            }
            if (!fallback_choice) {
                fallback_choice = std::move(candidate);
            }
        }
        return fallback_choice;
    }

    [[nodiscard]] inline target resolve_symbol_target(common const& opt, resolved const& r, std::string_view name) {
        auto found = try_resolve_symbol_target(opt, r, name);
        if (!found.has_value()) {
            throw soft_error(std::format("lsp: symbol not found: {}\n", name));
        }
        return std::move(*found);
    }

    [[nodiscard]] inline std::vector<std::filesystem::path> collect_files(std::vector<std::string_view> const& rest) {
        std::vector<std::filesystem::path> files;
        for (std::size_t i = 0; i < rest.size(); ++i) {
            if (rest[i] == "--file" && i + 1 < rest.size()) {
                files.emplace_back(std::string(rest[++i]));
            } else if (rest[i].starts_with("--file=")) {
                files.emplace_back(std::string(rest[i].substr(7)));
            }
        }
        return files;
    }

} // namespace dana::lsp_prompt
