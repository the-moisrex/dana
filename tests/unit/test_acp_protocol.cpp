// ACP base protocol (Phase 8B): newline framing, incremental decode, JSON-RPC
// message builders, content blocks, and session/update shapes.
#include "../../acp/protocol.hpp"

#include <cstdio>
#include <nlohmann/json.hpp>
#include <print>
#include <string>

using namespace dana::acp;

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
          "session/new",
          nlohmann::json{
            {"cwd", "/tmp"},
        });
        check(request.value("jsonrpc", "") == "2.0", "a request names JSON-RPC 2.0");
        check(request.value("id", 0) == 5, "a request carries its id");
        check(request.value("method", "") == "session/new", "a request carries its method");

        auto const notification = make_notification("session/cancel");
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

    void test_content_blocks() {
        auto const text = text_block("hello");
        check(text.value("type", "") == "text", "a text block has type text");
        check(text.value("text", "") == "hello", "a text block carries its text");

        auto const link = resource_link_block("file:///x", "x");
        check(link.value("type", "") == "resource_link", "a link block has type resource_link");
        check(link.value("uri", "") == "file:///x", "a link block carries its uri");
    }

    void test_prompt_text() {
        nlohmann::json const prompt = nlohmann::json::array({
          nlohmann::json{    {"type", "text"},                                {"text", "first"}},
          nlohmann::json{{"type", "resource"}, {"resource", nlohmann::json{{"text", "second"}}}},
          nlohmann::json{   {"type", "image"},                                    {"data", "x"}},
        });
        check(prompt_text(prompt) == "first\nsecond", "prompt text concatenates text and resource blocks");
        check(prompt_text(nlohmann::json::object()).empty(), "a non-array prompt has no text");
    }

    void test_session_updates() {
        auto const message = session_update("sess_1", agent_message_update("hi", "m1"));
        check(message.value("method", "") == "session/update", "an update is a session/update notification");
        check(message.at("params").value("sessionId", "") == "sess_1", "an update names its session");
        auto const update = message.at("params").at("update");
        check(update.value("sessionUpdate", "") == "agent_message_chunk", "an agent message chunk is typed");
        check(update.at("content").value("text", "") == "hi", "an agent message chunk carries text");
        check(update.value("messageId", "") == "m1", "an agent message chunk carries its message id");

        auto const tool = tool_call_update(
          "t1",
          "Run",
          "run",
          "execute",
          "in_progress",
          nlohmann::json{
            {"x", 1},
        });
        check(tool.value("sessionUpdate", "") == "tool_call", "a tool call update is typed");
        check(tool.value("toolCallId", "") == "t1", "a tool call update carries its id");
        check(tool.value("status", "") == "in_progress", "a tool call update carries its status");

        auto const done = tool_call_status_update("t1", "completed", nlohmann::json::array());
        check(done.value("sessionUpdate", "") == "tool_call_update", "a status update is typed");
        check(done.value("status", "") == "completed", "a status update carries its status");

        auto const timed = tool_call_status_update(
          "t1",
          "completed",
          nlohmann::json::array(),
          "build",
          300,
          nlohmann::json{
            {    "promptTokens", 10},
            {"completionTokens",  2},
            {     "totalTokens", 12},
        });
        check(timed.value("agent", "") == "build", "a tool status update can carry its agent");
        check(timed.value("durationMs", 0) == 300, "a tool status update can carry its duration");
        check(timed.at("usage").value("totalTokens", 0) == 12, "a tool status update can carry usage");

        auto const meta = message_meta_update(
          "m1",
          "build",
          2400,
          nlohmann::json{
            {    "promptTokens", 1100},
            {"completionTokens",  100},
            {     "totalTokens", 1200},
        },
          "gpt-4o");
        check(meta.value("sessionUpdate", "") == "message_meta", "message metadata is typed");
        check(meta.value("messageId", "") == "m1", "message metadata names its message");
        check(meta.value("agent", "") == "build", "message metadata carries its agent");
        check(meta.value("model", "") == "gpt-4o", "message metadata carries its model");
        check(meta.value("durationMs", 0) == 2400, "message metadata carries its duration");
        check(meta.at("usage").value("totalTokens", 0) == 1200, "message metadata carries usage");

        auto const usage = session_usage_update(1100, 100, 1200, 12'000, 32'000, "gpt-4o");
        check(usage.value("sessionUpdate", "") == "session_usage", "session usage is typed");
        check(usage.value("inputTokens", 0) == 1100, "session usage carries input tokens");
        check(usage.value("outputTokens", 0) == 100, "session usage carries output tokens");
        check(usage.value("totalTokens", 0) == 1200, "session usage carries total tokens");
        check(usage.value("contextTokens", 0) == 12'000, "session usage carries context tokens");
        check(usage.value("contextLimit", 0) == 32'000, "session usage carries the context limit");
        check(usage.value("model", "") == "gpt-4o", "session usage carries the resolved model");

        auto const changed = agent_changed_update("plan");
        check(changed.value("sessionUpdate", "") == "agent_changed", "an agent change update is typed");
        check(changed.value("agent", "") == "plan", "an agent change update carries the agent");

        auto const title = session_title_update("Fix titles", "offline");
        check(title.value("sessionUpdate", "") == "session_title", "a session title update is typed");
        check(title.value("title", "") == "Fix titles", "a session title update carries the title");
        check(title.value("source", "") == "offline", "a session title update carries its source");
        check(!session_title_update("Fix titles").contains("source"), "a title update may omit its source");

        auto const folded_output = chain_output_update("body", true, "m2", true);
        check(folded_output.value("plain", false), "a folded chain output can also be plain");
        check(folded_output.value("folded", false), "a chain output can ask the client to fold it");
        check(!chain_output_update("body").contains("folded"), "unfolded chain output omits the fold flag");

        auto const folded_tool = tool_call_status_update(
          "t1",
          "completed",
          nlohmann::json::array(),
          "build",
          10,
          nlohmann::json::object(),
          true);
        check(folded_tool.value("folded", false), "a tool status update can ask the client to fold it");
        check(!done.contains("folded"), "a normal tool status update omits the fold flag");

        auto const component = component_update(
          "table",
          nlohmann::json{
            {"columns", nlohmann::json::array()}
        },
          nlohmann::json{{"on_row_click", "act_1"}});
        check(component.value("sessionUpdate", "") == "component", "a component update is typed");
        check(component.value("kind", "") == "table", "a component update carries its kind");
        check(component.value("actions", nlohmann::json::object()).value("on_row_click", "") == "act_1",
              "a component update carries its action tokens");
        check(!component_update("alert",
                                nlohmann::json{
                                  {"body", "hi"}
        })
                 .contains("actions"),
              "a component update without actions omits the map");
        check(!component.contains("id") && !component.contains("append"),
              "a non-streaming component update omits id and append");
        auto const streamed = component_update(
          "cli",
          nlohmann::json{
            {"text", "out"}
        },
          nlohmann::json::object(),
          "c1",
          true);
        check(streamed.value("id", "") == "c1", "a streaming component update carries its id");
        check(streamed.value("append", false), "a streaming component update can append");

        auto const action = action_notification(
          "s1",
          "act_1",
          nlohmann::json{
            {"row", 2}
        });
        check(action.value("method", "") == "session/action", "an action notification has its method");
        check(action.at("params").value("sessionId", "") == "s1", "an action notification carries the session");
        check(action.at("params").value("token", "") == "act_1", "an action notification carries the token");
        check(action.at("params").at("payload").value("row", 0) == 2, "an action notification carries the payload");
    }

} // namespace

int main() {
    test_encode();
    test_decode_multiple();
    test_partial_feed();
    test_crlf_and_blank();
    test_malformed();
    test_builders();
    test_content_blocks();
    test_prompt_text();
    test_session_updates();

    if (failures != 0) {
        std::println(stderr, "{} acp protocol check(s) failed", failures);
        return 1;
    }
    std::println("all acp protocol tests passed");
    return 0;
}
