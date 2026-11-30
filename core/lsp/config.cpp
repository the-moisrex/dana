#include "config.hpp"

#include "../hash.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace dana::lsp {

    namespace {

        [[nodiscard]] std::string lower(std::string_view text) {
            std::string out(text);
            for (char& c : out) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return out;
        }

        [[nodiscard]] std::vector<std::string> split_words(std::string_view text) {
            std::vector<std::string> out;
            std::size_t              pos = 0;
            while (pos < text.size()) {
                auto const start = text.find_first_not_of(" \t\r\n", pos);
                if (start == std::string_view::npos) {
                    break;
                }
                auto const end = text.find_first_of(" \t\r\n", start);
                out.emplace_back(text.substr(start, end == std::string_view::npos ? end : end - start));
                pos = end == std::string_view::npos ? text.size() : end;
            }
            return out;
        }

        [[nodiscard]] std::vector<std::string> split_list(std::string_view text) {
            std::vector<std::string> out;
            for (auto& item : split_words(text)) {
                out.push_back(lower(item));
            }
            return out;
        }

        [[nodiscard]] std::string normalize_extension(std::string_view text) {
            while (!text.empty() && (text.front() == '.' || text.front() == ' ')) {
                text.remove_prefix(1);
            }
            return lower(text);
        }

        [[nodiscard]] std::vector<std::string> default_markers(std::string_view key) {
            if (key == "c" || key == "cpp") {
                return {"compile_commands.json", ".clangd", "CMakeLists.txt", "meson.build", "Makefile"};
            }
            if (key == "typescript" || key == "javascript" || key == "vue" || key == "svelte") {
                return {"tsconfig.json", "jsconfig.json", "package.json"};
            }
            if (key == "python") {
                return {"pyproject.toml", "setup.py", "setup.cfg", "requirements.txt", "Pipfile"};
            }
            if (key == "rust") {
                return {"Cargo.toml"};
            }
            if (key == "go") {
                return {"go.mod", "go.work"};
            }
            if (key == "java") {
                return {"pom.xml", "build.gradle", "build.gradle.kts", "settings.gradle", "settings.gradle.kts"};
            }
            if (key == "kotlin") {
                return {"build.gradle.kts", "settings.gradle.kts"};
            }
            if (key == "ruby") {
                return {"Gemfile", ".ruby-version"};
            }
            if (key == "php") {
                return {"composer.json"};
            }
            if (key == "csharp") {
                return {"global.json", "Directory.Build.props"};
            }
            if (key == "elixir") {
                return {"mix.exs"};
            }
            if (key == "haskell") {
                return {"stack.yaml", "cabal.project"};
            }
            if (key == "ocaml") {
                return {"dune-project", "dune"};
            }
            if (key == "clojure") {
                return {"deps.edn", "project.clj", "shadow-cljs.edn"};
            }
            if (key == "scala") {
                return {"build.sbt"};
            }
            if (key == "terraform") {
                return {".terraform", "terraform.tfstate"};
            }
            if (key == "nix") {
                return {"flake.nix", "default.nix"};
            }
            if (key == "dart") {
                return {"pubspec.yaml"};
            }
            if (key == "swift") {
                return {"Package.swift"};
            }
            if (key == "zig") {
                return {"build.zig"};
            }
            if (key == "cmake") {
                return {"CMakeLists.txt"};
            }
            if (key == "latex") {
                return {".latexmkrc", "latexmkrc"};
            }
            return {};
        }

        [[nodiscard]] std::optional<std::string> read_file(std::filesystem::path const& path) {
            std::ifstream file(path, std::ios::binary);
            if (!file) {
                return std::nullopt;
            }
            return std::string{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        }

        [[nodiscard]] std::vector<std::string>
        json_strings(json const& value, std::string_view field, std::string& error) {
            std::vector<std::string> out;
            if (value.is_string()) {
                out = split_words(value.get<std::string>());
            } else if (value.is_array()) {
                for (auto const& item : value) {
                    if (!item.is_string()) {
                        error = std::format("lsp config: {} must contain strings", field);
                        return {};
                    }
                    out.push_back(item.get<std::string>());
                }
            } else if (!value.is_null()) {
                error = std::format("lsp config: {} must be a string or an array", field);
            }
            return out;
        }

        [[nodiscard]] bool apply_json(server_config& server, json const& value, std::string& error) {
            if (!value.is_object()) {
                error = "lsp config: each server entry must be an object";
                return false;
            }

            if (value.contains("command")) {
                server.command = json_strings(value.at("command"), "command", error);
                if (!error.empty()) {
                    return false;
                }
            }
            if (value.contains("extensions")) {
                auto items = json_strings(value.at("extensions"), "extensions", error);
                if (!error.empty()) {
                    return false;
                }
                server.extensions.clear();
                for (auto& item : items) {
                    server.extensions.push_back(normalize_extension(item));
                }
            }
            if (value.contains("root_markers")) {
                server.root_markers = json_strings(value.at("root_markers"), "root_markers", error);
                if (!error.empty()) {
                    return false;
                }
            }
            if (value.contains("language_id") && value.at("language_id").is_string()) {
                server.language_id = value.at("language_id").get<std::string>();
            }
            if (value.contains("initialization_options")) {
                server.initialization_options = value.at("initialization_options");
            }
            if (value.contains("settings")) {
                server.settings = value.at("settings");
            }
            if (value.contains("transport") && value.at("transport").is_string()) {
                server.transport = value.at("transport").get<std::string>();
            }
            if (value.contains("path") && value.at("path").is_string()) {
                server.socket_path = value.at("path").get<std::string>();
            }
            if (value.contains("socket_path") && value.at("socket_path").is_string()) {
                server.socket_path = value.at("socket_path").get<std::string>();
            }
            if (value.contains("host") && value.at("host").is_string()) {
                server.host = value.at("host").get<std::string>();
            }
            if (value.contains("port") && value.at("port").is_number_integer()) {
                server.port = value.at("port").get<int>();
            }
            if (value.contains("initialized") && value.at("initialized").is_boolean()) {
                server.initialized = value.at("initialized").get<bool>();
            }
            if (value.contains("shared") && value.at("shared").is_boolean()) {
                server.shared = value.at("shared").get<bool>();
            }
            if (value.contains("env")) {
                server.env = json_strings(value.at("env"), "env", error);
                if (!error.empty()) {
                    return false;
                }
            }
            return true;
        }

        [[nodiscard]] std::optional<std::filesystem::path> user_config_path() {
            if (char const* xdg = std::getenv("XDG_CONFIG_HOME"); xdg != nullptr && *xdg != '\0') {
                return std::filesystem::path(xdg) / "dana" / "lsp.json";
            }
            if (char const* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
                return std::filesystem::path(home) / ".config" / "dana" / "lsp.json";
            }
            return std::nullopt;
        }

        [[nodiscard]] bool load_file(config& cfg, std::filesystem::path const& path, std::string& error) {
            auto const text = read_file(path);
            if (!text) {
                error = std::format("lsp: cannot read config {}", path.string());
                return false;
            }
            json parsed = json::parse(*text, nullptr, false);
            if (parsed.is_discarded()) {
                error = std::format("lsp: malformed JSON in {}", path.string());
                return false;
            }
            if (!parsed.is_object()) {
                error = std::format("lsp: {} must contain a JSON object", path.string());
                return false;
            }

            if (parsed.contains("idle_seconds") && parsed.at("idle_seconds").is_number_unsigned()) {
                cfg.idle_seconds = parsed.at("idle_seconds").get<std::size_t>();
            }
            if (parsed.contains("broker") && parsed.at("broker").is_object()) {
                auto const& broker = parsed.at("broker");
                if (broker.contains("idle_seconds") && broker.at("idle_seconds").is_number_unsigned()) {
                    cfg.idle_seconds = broker.at("idle_seconds").get<std::size_t>();
                }
            }

            if (parsed.contains("servers")) {
                if (!parsed.at("servers").is_object()) {
                    error = std::format("lsp: `servers` in {} must be an object", path.string());
                    return false;
                }
                for (auto const& [key, value] : parsed.at("servers").items()) {
                    server_config server;
                    if (auto const existing = cfg.servers.find(key); existing != cfg.servers.end()) {
                        server = existing->second;
                    } else {
                        server.key = key;
                    }
                    if (!apply_json(server, value, error)) {
                        return false;
                    }
                    server.key       = key;
                    cfg.servers[key] = std::move(server);
                }
            }
            return true;
        }

        void add_server(std::vector<server_config>& servers,
                        std::string                 key,
                        std::string                 extensions,
                        std::vector<std::string>    command,
                        std::string                 language_id = {}) {
            server_config server;
            server.key          = std::move(key);
            server.extensions   = split_list(extensions);
            server.command      = std::move(command);
            server.language_id  = language_id.empty() ? server.key : std::move(language_id);
            server.root_markers = default_markers(server.key);
            servers.push_back(std::move(server));
        }

    } // namespace

    std::vector<server_config> builtin_servers() {
        std::vector<server_config> servers;
        servers.reserve(80);

        add_server(servers, "c", "c h", {"clangd"});
        add_server(servers, "cpp", "cc cpp cxx c++ hpp hh hxx ixx inl m mm cu cuh", {"clangd"});
        add_server(servers, "typescript", "ts tsx mts cts", {"typescript-language-server", "--stdio"});
        add_server(servers, "javascript", "js jsx mjs cjs", {"typescript-language-server", "--stdio"});
        add_server(servers, "python", "py pyi", {"pyright-langserver", "--stdio"});
        add_server(servers, "rust", "rs", {"rust-analyzer"});
        add_server(servers, "go", "go", {"gopls"});
        add_server(servers, "java", "java", {"jdtls", "-data", "{workspace}"});
        add_server(servers, "kotlin", "kt kts", {"kotlin-language-server"});
        add_server(servers, "ruby", "rb rake gemspec", {"solargraph", "stdio"});
        add_server(servers, "php", "php", {"intelephense", "--stdio"});
        add_server(servers, "csharp", "cs", {"csharp-ls"});
        add_server(servers, "fsharp", "fs fsi fsx", {"fsautocomplete", "--background-service-enabled"});
        add_server(servers, "lua", "lua", {"lua-language-server"});
        add_server(servers, "bash", "sh bash zsh", {"bash-language-server", "start"});
        add_server(servers, "yaml", "yaml yml", {"yaml-language-server", "--stdio"});
        add_server(servers, "json", "json jsonc", {"vscode-json-language-server", "--stdio"});
        add_server(servers, "html", "html htm", {"vscode-html-language-server", "--stdio"});
        add_server(servers, "css", "css scss less", {"vscode-css-language-server", "--stdio"});
        add_server(servers, "vue", "vue", {"vue-language-server", "--stdio"});
        add_server(servers, "svelte", "svelte", {"svelteserver", "--stdio"});
        add_server(servers, "zig", "zig zon", {"zls"});
        add_server(servers, "swift", "swift", {"sourcekit-lsp"});
        add_server(servers, "dart", "dart", {"dart", "language-server", "--protocol=lsp"});
        add_server(servers, "elixir", "ex exs", {"elixir-ls"});
        add_server(servers, "haskell", "hs lhs", {"haskell-language-server", "--lsp"});
        add_server(servers, "ocaml", "ml mli re rei", {"ocamllsp"});
        add_server(servers, "clojure", "clj cljs cljc edn", {"clojure-lsp"});
        add_server(servers, "scala", "scala sbt sc", {"metals"});
        add_server(servers, "terraform", "tf tfvars", {"terraform-ls", "serve"});
        add_server(servers, "dockerfile", "Dockerfile dockerfile", {"docker-langserver", "--stdio"});
        add_server(servers, "sql", "sql", {"sql-language-server", "up", "--method", "stdio"});
        add_server(servers, "markdown", "md markdown", {"marksman", "server"});
        add_server(servers, "latex", "tex bib", {"texlab"});
        add_server(servers, "cmake", "cmake", {"cmake-language-server"});
        add_server(servers, "nix", "nix", {"nil"});
        add_server(servers, "r", "r R", {"R", "--no-save", "--slave", "-e", "languageserver::run()"});
        add_server(servers, "julia", "jl", {"julia", "--startup-file=no", "-e", "using LanguageServer; runserver()"});
        add_server(servers, "perl", "pl pm", {"perlnavigator"});
        add_server(servers, "fortran", "f f90 f95 f03 f08 for", {"fortls"});
        add_server(servers, "erlang", "erl hrl", {"erlang_ls"});
        add_server(servers, "gleam", "gleam", {"gleam", "lsp"});
        add_server(servers, "odin", "odin", {"ols"});
        add_server(servers, "nim", "nim nims", {"nimlangserver"});
        add_server(servers, "crystal", "cr", {"crystalline"});
        add_server(servers, "d", "d", {"serve-d"});
        add_server(servers, "pascal", "pas pp", {"pasls"});
        add_server(servers, "ada", "adb ads", {"ada_language_server"});
        add_server(servers,
                   "powershell",
                   "ps1 psm1 psd1",
                   {"pwsh", "-NoLogo", "-NoProfile", "-Command", "Start-EditorServices"});
        add_server(servers, "graphql", "graphql gql", {"graphql-lsp", "server", "-m", "stream"});
        add_server(servers, "protobuf", "proto", {"buf", "beta", "lsp"});
        add_server(servers, "toml", "toml", {"taplo", "lsp", "stdio"});
        add_server(servers, "xml", "xml xsd xsl xslt", {"xml-language-server"});
        add_server(servers, "verilog", "v vh sv svh", {"verible-verilog-ls"});
        add_server(servers, "vala", "vala vapi", {"vala-language-server"});
        add_server(servers, "glsl", "glsl vert frag geom comp", {"glsl_analyzer"});
        add_server(servers, "typst", "typ", {"typst-lsp"});
        add_server(servers, "prisma", "prisma", {"prisma-language-server", "--stdio"});
        add_server(servers, "solidity", "sol", {"solidity-ls", "--stdio"});
        add_server(servers, "vim", "vim", {"vim-language-server"});
        add_server(servers, "qml", "qml", {"qmlls"});
        add_server(servers, "gdscript", "gd", {"godot", "--language-server"});
        add_server(servers, "assembly", "s asm", {"asm-lsp"});
        add_server(servers, "webassembly", "wat", {"wat-lsp"});
        add_server(servers, "move", "move", {"move-analyzer"});
        add_server(servers, "cairo", "cairo", {"cairo-language-server"});
        add_server(servers, "coq", "v", {"coq-lsp"});
        add_server(servers, "lean", "lean", {"lean", "--server"});
        add_server(servers, "agda", "agda", {"agda", "--lsp"});
        add_server(servers, "idris", "idr", {"idris2-lsp"});
        add_server(servers, "elm", "elm", {"elm-language-server"});
        add_server(servers, "purescript", "purs", {"purs", "ide"});
        add_server(servers, "rescript", "res resi", {"rescript-language-server", "--stdio"});
        add_server(servers, "fennel", "fnl", {"fennel-ls"});
        add_server(servers, "janet", "janet", {"janet-lsp"});
        add_server(servers, "scheme", "scm ss", {"scheme-langserver"});
        add_server(servers, "commonlisp", "lisp lsp cl", {"cl-lsp"});
        add_server(servers, "emacs-lisp", "el", {"emacs-lsp"});
        add_server(servers, "alloy", "als", {"alloy-lsp"});
        add_server(servers, "tla", "tla", {"tlaplus-lsp"});
        add_server(servers, "smt", "smt2", {"smt-lsp"});
        add_server(servers, "ansible", "ansible.yml ansible.yaml", {"ansible-language-server", "--stdio"});
        add_server(servers, "helm", "Chart.yaml values.yaml", {"helm-ls"});

        return servers;
    }

    config load_config(std::filesystem::path const&                root,
                       std::optional<std::filesystem::path> const& explicit_path,
                       std::string&                                error) {
        config cfg;
        for (auto& server : builtin_servers()) {
            cfg.servers[server.key] = std::move(server);
        }

        auto load_optional = [&](std::filesystem::path const& path) {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(path, ec)) {
                return true;
            }
            return load_file(cfg, path, error);
        };

        if (explicit_path) {
            return load_file(cfg, *explicit_path, error) ? cfg : config{};
        }

        if (char const* env_config = std::getenv("PROMPT_LSP_CONFIG"); env_config != nullptr && *env_config != '\0') {
            return load_file(cfg, env_config, error) ? cfg : config{};
        }

        if (auto const user = user_config_path(); user) {
            if (!load_optional(*user)) {
                return {};
            }
        }

        if (!root.empty()) {
            // Walk up from the working directory (or git root) so a project
            // config is found even when the prompt runs from a subdirectory.
            std::error_code ec;
            auto            current = std::filesystem::absolute(root, ec);
            if (ec) {
                current = root;
            }
            for (;;) {
                for (auto const& name : {std::string_view{".lsp.json"}, std::string_view{"lsp.json"}}) {
                    auto const candidate = current / std::filesystem::path(name);
                    if (std::filesystem::is_regular_file(candidate, ec)) {
                        return load_file(cfg, candidate, error) ? cfg : config{};
                    }
                }
                auto const parent = current.parent_path();
                if (parent.empty() || parent == current) {
                    break;
                }
                current = parent;
            }
        }

        return cfg;
    }

    server_config const* find_server(config const& cfg, std::string_view path, std::string_view lang_override) {
        if (!lang_override.empty()) {
            auto const key = lower(lang_override);
            if (auto const it = cfg.servers.find(key); it != cfg.servers.end()) {
                return &it->second;
            }
            auto const extension = normalize_extension(lang_override);
            for (auto const& [name, server] : cfg.servers) {
                if (std::ranges::find(server.extensions, extension) != server.extensions.end()) {
                    return &server;
                }
            }
            return nullptr;
        }

        if (path.empty()) {
            return nullptr;
        }

        std::filesystem::path const file(path);
        auto const                  filename  = lower(file.filename().string());
        auto const                  extension = normalize_extension(file.extension().string());

        for (auto const& [name, server] : cfg.servers) {
            for (auto const& candidate : server.extensions) {
                if (candidate == filename || candidate == extension) {
                    return &server;
                }
            }
        }
        return nullptr;
    }

    std::filesystem::path
    find_root(server_config const& server, std::filesystem::path const& start, std::filesystem::path const& git_root) {
        std::error_code ec;
        auto const      absolute = std::filesystem::absolute(start, ec);
        auto            current  = ec ? start : absolute;
        if (std::filesystem::is_regular_file(current, ec)) {
            current = current.parent_path();
        }
        if (current.empty()) {
            current = std::filesystem::current_path(ec);
        }

        for (auto probe = current;; probe = probe.parent_path()) {
            for (auto const& marker : server.root_markers) {
                std::error_code exists_error;
                if (std::filesystem::exists(probe / marker, exists_error)) {
                    return probe;
                }
            }
            auto const parent = probe.parent_path();
            if (parent.empty() || parent == probe) {
                break;
            }
        }

        if (!git_root.empty()) {
            return git_root;
        }
        return current;
    }

    std::string language_id_for(server_config const& server, std::string_view path) {
        if (!server.language_id.empty()) {
            return server.language_id;
        }
        auto const extension = normalize_extension(std::filesystem::path(path).extension().string());
        if (extension == "tsx") {
            return "typescriptreact";
        }
        if (extension == "jsx") {
            return "javascriptreact";
        }
        if (extension == "ts" || extension == "mts" || extension == "cts") {
            return "typescript";
        }
        if (extension == "js" || extension == "mjs" || extension == "cjs") {
            return "javascript";
        }
        if (extension == "h" && (server.key == "c" || server.key == "cpp")) {
            return server.key;
        }
        if (!server.key.empty()) {
            return server.key;
        }
        return "plaintext";
    }

    server_config make_command_override(std::string_view command_text) {
        server_config server;
        server.key         = "override";
        server.command     = split_words(command_text);
        server.language_id = {};
        server.shared      = true;
        return server;
    }

    json server_to_json(server_config const& server) {
        return json{
          {                   "key",                    server.key},
          {               "command",                server.command},
          {            "extensions",             server.extensions},
          {          "root_markers",           server.root_markers},
          {           "language_id",            server.language_id},
          {"initialization_options", server.initialization_options},
          {              "settings",               server.settings},
          {             "transport",              server.transport},
          {           "socket_path",            server.socket_path},
          {                  "host",                   server.host},
          {                  "port",                   server.port},
          {           "initialized",            server.initialized},
          {                "shared",                 server.shared},
          {                   "env",                    server.env},
        };
    }

    server_config server_from_json(json const& value, std::string& error) {
        server_config server;
        if (!value.is_object()) {
            error = "lsp: server entry must be an object";
            return server;
        }
        server.key = value.value("key", std::string{});
        if (!apply_json(server, value, error)) {
            return server;
        }
        return server;
    }

    std::string config_fingerprint(server_config const& server) {
        std::string material  = server.key;
        material             += '\n';
        for (auto const& arg : server.command) {
            material += arg;
            material += '\x1f';
        }
        material += '\n';
        material += server.transport;
        material += '\n';
        material += server.socket_path;
        material += '\n';
        material += server.host;
        material += ':';
        material += std::to_string(server.port);
        material += '\n';
        material += server.initialized ? "1" : "0";
        material += '\n';
        material += server.initialization_options.dump();
        material += '\n';
        material += server.settings.dump();
        material += '\n';
        for (auto const& item : server.env) {
            material += item;
            material += '\x1f';
        }
        return std::format("{:08x}", hash::fnv1a_32(material));
    }

} // namespace dana::lsp
