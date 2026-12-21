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
#include "../runtime/errors.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/file_scope.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_registry.hpp"

#include <chrono>
#include <cstddef>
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

    struct [[nodiscard]] common {
        std::optional<std::string>           server;
        std::string                          lang;
        std::optional<std::filesystem::path> config;
        std::chrono::milliseconds            timeout{30'000};
        bool                                 verbose   = false;
        bool                                 no_broker = false;
        bool                                 json      = false;
        std::vector<std::string_view>        rest;
    };

    [[nodiscard]] inline common parse_common(text::string_views args) {
        common out;
        for (std::size_t i = 0; i < args.size(); ++i) {
            auto const arg  = args[i];
            auto const next = [&]() -> std::string_view {
                return i + 1 < args.size() ? args[++i] : std::string_view{};
            };
            if (arg == "--server") {
                out.server = std::string(next());
            } else if (arg == "--lang") {
                out.lang = std::string(next());
            } else if (arg == "--config") {
                out.config = std::filesystem::path(std::string(next()));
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

    [[nodiscard]] inline resolved
    resolve_server(basic_context const& v, common const& opt, std::filesystem::path const& file_hint) {
        std::string error;
        auto const  config_root = v.env().git_root.empty() ? v.env().working_dir : v.env().git_root;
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
            throw soft_error(
              std::format("lsp: no language server configured for {} (pass --lang or --server)\n", detail));
        }

        auto const root = lsp::find_root(*found, file_hint.empty() ? v.env().working_dir : file_hint, v.env().git_root);
        return resolved{
          .config = std::move(cfg),
          .server = *found,
          .root   = root,
        };
    }

    [[nodiscard]] inline std::vector<json> run_sequence(
      basic_context const&                             v,
      common const&                                    opt,
      resolved const&                                  r,
      std::vector<std::pair<std::string, json>> const& steps) {
        std::string       error;
        std::vector<json> results;
        results.reserve(steps.size());

        // The broker may have been started from another directory, so every
        // path sent over the socket must be absolute.
        auto const normalize = [&](json params) {
            if (params.is_object() && params.contains("path") && params.at("path").is_string()) {
                std::filesystem::path path(params.at("path").get<std::string>());
                if (!path.is_absolute()) {
                    std::error_code ec;
                    auto const      base =
                      v.env().working_dir.empty() ? std::filesystem::current_path(ec) : v.env().working_dir;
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
                    throw soft_error(error + "\n");
                }
                results.push_back(conn->call(method, normalize(params), error));
                if (!error.empty()) {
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
            throw soft_error(error + "\n");
        }
        for (auto const& [method, params] : steps) {
            results.push_back(lsp::execute_operation(*client, method, normalize(params), error));
            if (!error.empty()) {
                client->shutdown();
                throw soft_error(error + "\n");
            }
        }
        client->shutdown();
        return results;
    }

    [[nodiscard]] inline json
    run(basic_context const& v, common const& opt, resolved const& r, std::string_view method, json params) {
        auto results = run_sequence(
          v,
          opt,
          r,
          {
            {std::string(method), std::move(params)}
        });
        return results.empty() ? json{} : std::move(results.front());
    }

    [[nodiscard]] inline std::string query_encoding(basic_context const& v, common const& opt, resolved const& r) {
        (void) v;
        std::string error;
        if (!opt.no_broker && r.server.shared) {
            auto conn = lsp::broker_connection::acquire(r.root, r.server, r.config.idle_seconds, opt.verbose, error);
            if (!conn) {
                throw soft_error(error + "\n");
            }
            auto result = conn->call("encoding", json::object(), error);
            if (!error.empty()) {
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
            throw soft_error(error + "\n");
        }
        auto const encoding = client->encoding();
        client->shutdown();
        return encoding;
    }

    [[nodiscard]] inline std::string display_path(basic_context const& v, std::filesystem::path const& path) {
        std::optional<std::filesystem::path> root =
          v.env().git_root.empty() ? std::nullopt : std::optional<std::filesystem::path>(v.env().git_root);
        return fs::relative_path(path, root).generic_string();
    }

    // Resolve a FILE argument through the chain's `.files.scope`, falling back to
    // the normal resolver. A path that does not exist is returned unchanged.
    [[nodiscard]] inline std::filesystem::path resolve_file(basic_context const& v, std::filesystem::path const& path) {
        file_filter const filter = file_filter::from(v.prior(), v.env());
        if (auto const resolved = filter.resolve(v.env(), path.string())) {
            return *resolved;
        }
        return path;
    }

    // The explicit files, or the files the chain already mentioned (for example
    // `.read a.cpp .lsp.diagnostics`), minus the chain's exclusions. This mirrors
    // `.clang-tidy`'s selection so the `lsp.*` prompts compose with `.read`.
    [[nodiscard]] inline std::vector<std::filesystem::path> target_files(
      basic_context const&                      v,
      std::vector<std::filesystem::path> const& explicit_files) {
        file_filter const                  filter = file_filter::from(v.prior(), v.env());
        std::vector<std::filesystem::path> files;
        if (!explicit_files.empty()) {
            files.reserve(explicit_files.size());
            for (auto const& path : explicit_files) {
                if (auto const resolved = filter.resolve(v.env(), path.string())) {
                    files.push_back(*resolved);
                } else {
                    files.push_back(path);
                }
            }
        } else {
            for (auto const& key : file_scope(v.prior()).files()) {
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
    [[nodiscard]] inline std::filesystem::path chain_file(basic_context const& v) {
        auto const files = target_files(v, {});
        return files.empty() ? std::filesystem::path{} : files.front();
    }

    [[nodiscard]] inline std::string format_location(basic_context const& v, lsp::location const& loc) {
        return std::format("{}:{}:{}",
                           display_path(v, loc.path),
                           loc.range.start.line + 1,
                           loc.range.start.character + 1);
    }

    [[nodiscard]] inline std::string format_symbol(basic_context const& v, lsp::symbol_info const& sym) {
        auto const kind = lsp::symbol_kind_name(sym.kind);
        auto const path = sym.path.empty() ? std::string{"<unknown>"} : display_path(v, sym.path);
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

    [[nodiscard]] inline json symbol_to_json(basic_context const& v, lsp::symbol_info const& sym) {
        return json{
          {"name", sym.name},
          {"kind", lsp::symbol_kind_name(sym.kind)},
          {"kind_id", sym.kind},
          {"container", sym.container},
          {"path", sym.path.empty() ? std::string{} : display_path(v, sym.path)},
          {"line", sym.range.start.line + 1},
          {"column", sym.range.start.character + 1},
        };
    }

    [[nodiscard]] inline json location_to_json(basic_context const& v, lsp::location const& loc) {
        return json{
          {"path", display_path(v, loc.path)},
          {"line", loc.range.start.line + 1},
          {"column", loc.range.start.character + 1},
          {"end_line", loc.range.end.line + 1},
          {"end_column", loc.range.end.character + 1},
        };
    }

    [[nodiscard]] inline std::string hover_text(json const& result) {
        if (!result.is_object() || !result.contains("contents")) {
            return {};
        }
        auto const& contents = result.at("contents");
        auto        render   = [](json const& value) -> std::string {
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

    [[nodiscard]] inline target
    resolve_symbol_target(basic_context const& v, common const& opt, resolved const& r, std::string_view name) {
        auto const result =
          run(v,
              opt,
              r,
              "symbols",
              json{
                {"query", std::string(name)}
        });
        auto const symbols = lsp::collect_symbols(result);
        for (auto const& symbol : symbols) {
            if (symbol.path.empty()) {
                continue;
            }
            return target{.path = symbol.path, .pos = symbol.range.start, .has_position = true};
        }
        throw soft_error(std::format("lsp: symbol not found: {}\n", name));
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
