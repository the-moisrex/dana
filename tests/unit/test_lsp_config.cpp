#include "../../core/lsp/config.hpp"

#include <cstdio>
#include <print>
#include <string>

using dana::lsp::builtin_servers;
using dana::lsp::config_fingerprint;
using dana::lsp::find_server;
using dana::lsp::make_command_override;
using dana::lsp::server_from_json;
using dana::lsp::server_to_json;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    void test_registry_is_large() {
        auto const servers = builtin_servers();
        check(servers.size() > 60, "the built-in registry covers many languages");
    }

    void test_find_by_extension() {
        dana::lsp::config cfg;
        for (auto const& server : builtin_servers()) {
            cfg.servers[server.key] = server;
        }
        auto const* cpp = find_server(cfg, "src/main.cpp", {});
        check(cpp != nullptr && cpp->key == "cpp", "a .cpp file finds clangd");
        auto const* ts = find_server(cfg, "src/app.ts", {});
        check(ts != nullptr && ts->key == "typescript", "a .ts file finds the TypeScript server");
        auto const* py = find_server(cfg, "tool.py", {});
        check(py != nullptr && py->key == "python", "a .py file finds pyright");
    }

    void test_find_by_language() {
        dana::lsp::config cfg;
        for (auto const& server : builtin_servers()) {
            cfg.servers[server.key] = server;
        }
        auto const* rust = find_server(cfg, {}, "rust");
        check(rust != nullptr && rust->key == "rust", "--lang rust finds rust-analyzer");
    }

    void test_command_override() {
        auto const server = make_command_override("clangd --background-index");
        check(server.command.size() == 2, "the command is split into argv");
        check(server.command.at(0) == "clangd", "the program is first");
        check(server.command.at(1) == "--background-index", "the flag is second");
    }

    void test_fingerprint_is_stable() {
        auto const a = make_command_override("clangd");
        auto const b = make_command_override("clangd");
        check(config_fingerprint(a) == config_fingerprint(b), "the same server has the same fingerprint");
        auto const c = make_command_override("clangd --background-index");
        check(config_fingerprint(a) != config_fingerprint(c), "different commands have different fingerprints");
    }

    void test_json_round_trip() {
        auto const  original = make_command_override("gopls -remote=auto");
        std::string error;
        auto const  back = server_from_json(server_to_json(original), error);
        check(error.empty(), "the JSON round trip succeeds");
        check(back.command == original.command, "the command survives the round trip");
        check(config_fingerprint(back) == config_fingerprint(original), "the fingerprint survives the round trip");
    }

} // namespace

int main() {
    test_registry_is_large();
    test_find_by_extension();
    test_find_by_language();
    test_command_override();
    test_fingerprint_is_stable();
    test_json_round_trip();
    if (failures != 0) {
        std::println(stderr, "{} failure(s)", failures);
        return 1;
    }
    return 0;
}
