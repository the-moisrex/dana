#include "../../core/lsp/protocol.hpp"

#include <cstdio>
#include <print>
#include <string>
#include <string_view>

using dana::lsp::encode_message;
using dana::lsp::make_notification;
using dana::lsp::make_request;
using dana::lsp::message_decoder;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    void test_round_trip() {
        auto const encoded = encode_message(make_request(
          7,
          "textDocument/hover",
          {
            {
             "x", 1,
             },
        }));
        check(encoded.starts_with("Content-Length: "), "the frame carries a Content-Length header");

        message_decoder decoder;
        decoder.feed(encoded);
        auto const message = decoder.next();
        check(message.has_value(), "one complete message decodes");
        if (message.has_value()) {
            check(message->at("id") == 7, "the id survives");
            check(message->at("method") == "textDocument/hover", "the method survives");
        }
        check(!decoder.next().has_value(), "no second message");
    }

    void test_two_messages_in_one_chunk() {
        std::string const chunk =
          encode_message(make_notification("initialized")) + encode_message(make_notification("exit"));
        message_decoder decoder;
        decoder.feed(chunk);
        check(decoder.next().has_value(), "first message decodes");
        check(decoder.next().has_value(), "second message decodes");
        check(!decoder.next().has_value(), "the buffer is drained");
        check(!decoder.failed(), "the decoder is healthy");
    }

    void test_partial_message() {
        auto const      encoded = encode_message(make_notification("initialized"));
        message_decoder decoder;
        decoder.feed(encoded.substr(0, 5));
        check(!decoder.next().has_value(), "a partial header yields nothing");
        decoder.feed(encoded.substr(5));
        check(decoder.next().has_value(), "the rest completes the message");
    }

    void test_malformed_json() {
        message_decoder decoder;
        decoder.feed("Content-Length: 3\r\n\r\nnot");
        check(!decoder.next().has_value(), "malformed JSON yields nothing");
        check(decoder.failed(), "the decoder records the failure");
    }

    void test_missing_length() {
        message_decoder decoder;
        decoder.feed("Content-Type: application/json\r\n\r\n{}");
        check(!decoder.next().has_value(), "a missing Content-Length yields nothing");
        check(decoder.failed(), "the decoder records the failure");
    }

} // namespace

int main() {
    test_round_trip();
    test_two_messages_in_one_chunk();
    test_partial_message();
    test_malformed_json();
    test_missing_length();
    if (failures != 0) {
        std::println(stderr, "{} failure(s)", failures);
        return 1;
    }
    return 0;
}
