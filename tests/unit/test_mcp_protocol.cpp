// MCP base protocol (Phase 8A): newline framing, incremental decode, and the
// JSON-RPC message builders.
#include "../../mcp/protocol.hpp"

#include <cstdio>
#include <nlohmann/json.hpp>
#include <print>
#include <string>

using dana::mcp::encode;
using dana::mcp::kMethodNotFound;
using dana::mcp::make_error_response;
using dana::mcp::make_notification;
using dana::mcp::make_request;
using dana::mcp::make_response;
using dana::mcp::message_decoder;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    void test_encode() {
        nlohmann::json const message{
          {"jsonrpc",  "2.0"},
          {     "id",      1},
          { "method", "ping"},
        };
        std::string const encoded = encode(message);
        check(!encoded.empty() && encoded.back() == '\n', "a message is newline-terminated");
        check(encoded.find('\n') == encoded.size() - 1, "a message has one trailing newline");
    }

    void test_decode_multiple() {
        message_decoder decoder;
        decoder.feed("{\"id\":1}\n{\"id\":2}\n");
        auto const first = decoder.next();
        check(first.has_value() && first->value("id", 0) == 1, "the first message decodes");
        auto const second = decoder.next();
        check(second.has_value() && second->value("id", 0) == 2, "the second message decodes");
        check(!decoder.next().has_value(), "no third message");
        check(!decoder.failed(), "a clean stream did not fail");
    }

    void test_partial_feed() {
        message_decoder decoder;
        decoder.feed("{\"id\":");
        check(!decoder.next().has_value(), "an incomplete line yields nothing");
        decoder.feed("7}\n");
        auto const message = decoder.next();
        check(message.has_value() && message->value("id", 0) == 7, "a completed line decodes");
    }

    void test_crlf_and_blank() {
        message_decoder decoder;
        decoder.feed("\r\n{\"id\":3}\r\n");
        auto const message = decoder.next();
        check(message.has_value() && message->value("id", 0) == 3, "CRLF and a blank line are accepted");
    }

    void test_malformed() {
        message_decoder decoder;
        decoder.feed("not json\n");
        check(!decoder.next().has_value(), "malformed JSON yields nothing");
        check(decoder.failed(), "malformed JSON is reported");
        check(!decoder.error().empty(), "the error has a message");
    }

    void test_builders() {
        auto const request = make_request(
          5,
          "tools/list",
          nlohmann::json{
            {"cursor", "x"},
        });
        check(request.value("jsonrpc", "") == "2.0", "a request names JSON-RPC 2.0");
        check(request.value("id", 0) == 5, "a request carries its id");
        check(request.value("method", "") == "tools/list", "a request carries its method");

        auto const notification = make_notification("notifications/initialized");
        check(!notification.contains("id"), "a notification has no id");

        auto const response = make_response(
          5,
          nlohmann::json{
            {"ok", true},
        });
        check(response.value("id", 0) == 5, "a response echoes the id");
        check(response.at("result").value("ok", false), "a response carries the result");

        auto const failure = make_error_response(5, kMethodNotFound, "no");
        check(failure.at("error").value("code", 0) == kMethodNotFound, "an error carries its code");
        check(failure.at("error").value("message", "") == "no", "an error carries its message");
    }

} // namespace

int main() {
    test_encode();
    test_decode_multiple();
    test_partial_feed();
    test_crlf_and_blank();
    test_malformed();
    test_builders();

    if (failures != 0) {
        std::println(stderr, "{} mcp protocol check(s) failed", failures);
        return 1;
    }
    std::println("all mcp protocol tests passed");
    return 0;
}
