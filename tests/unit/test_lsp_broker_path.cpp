#include "../../core/lsp/broker_client.hpp"

#include <cstdio>
#include <filesystem>
#include <print>
#include <string>

using dana::lsp::broker_socket_path;
using dana::lsp::make_command_override;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    void test_deterministic() {
        auto const server = make_command_override("clangd");
        auto const a      = broker_socket_path("/tmp/project", server);
        auto const b      = broker_socket_path("/tmp/project", server);
        check(a == b, "the same root and server produce the same socket");
        check(a.extension() == ".sock", "the socket ends in .sock");
    }

    void test_root_and_server_change_the_path() {
        auto const clangd = make_command_override("clangd");
        auto const gopls  = make_command_override("gopls");
        auto const a      = broker_socket_path("/tmp/project-a", clangd);
        auto const b      = broker_socket_path("/tmp/project-b", clangd);
        auto const c      = broker_socket_path("/tmp/project-a", gopls);
        check(a != b, "a different root produces a different socket");
        check(a != c, "a different server produces a different socket");
    }

} // namespace

int main() {
    test_deterministic();
    test_root_and_server_change_the_path();
    if (failures != 0) {
        std::println(stderr, "{} failure(s)", failures);
        return 1;
    }
    return 0;
}
