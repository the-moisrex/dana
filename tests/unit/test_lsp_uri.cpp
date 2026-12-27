#include "../../core/lsp/uri.hpp"

#include <cstdio>
#include <filesystem>
#include <print>
#include <string>

using dana::lsp::path_to_uri;
using dana::lsp::percent_decode;
using dana::lsp::percent_encode;
using dana::lsp::uri_to_path;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    void test_percent_round_trip() {
        std::string const original = "a b#c%d?e";
        auto const        encoded  = percent_encode(original);
        check(!encoded.contains(' '), "spaces are encoded");
        check(percent_decode(encoded) == original, "percent decoding reverses encoding");
    }

    void test_plain_path_round_trip() {
        auto const path = std::filesystem::path("/tmp/dana/lsp/test.cpp");
        auto const uri  = path_to_uri(path);
        check(uri.starts_with("file:///"), "an absolute path becomes a file URI");
        auto const back = uri_to_path(uri);
        check(back.has_value(), "the URI decodes");
        if (back.has_value()) {
            check(*back == path, "the path survives the round trip");
        }
    }

    void test_spaces_and_unicode() {
        auto const path = std::filesystem::path("/tmp/dana/with space/naïve.cpp");
        auto const uri  = path_to_uri(path);
        check(!uri.contains(' '), "a space is percent-encoded");
        auto const back = uri_to_path(uri);
        check(back.has_value(), "a path with spaces and UTF-8 survives");
        if (back.has_value()) {
            check(*back == path, "a path with spaces and UTF-8 survives");
        }
    }

    void test_localhost_authority() {
        auto const back = uri_to_path("file://localhost/tmp/x.cpp");
        check(back.has_value(), "localhost is accepted");
        if (back.has_value()) {
            check(*back == std::filesystem::path("/tmp/x.cpp"), "the localhost authority is dropped");
        }
    }

    void test_non_file_uri() {
        check(!uri_to_path("https://example.com/x.cpp").has_value(), "a non-file URI is rejected");
    }

} // namespace

int main() {
    test_percent_round_trip();
    test_plain_path_round_trip();
    test_spaces_and_unicode();
    test_localhost_authority();
    test_non_file_uri();
    if (failures != 0) {
        std::println(stderr, "{} failure(s)", failures);
        return 1;
    }
    return 0;
}
