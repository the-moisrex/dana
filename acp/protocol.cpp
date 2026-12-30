#include "protocol.hpp"

#include "core/strings.hpp"

#include <string>
#include <string_view>
#include <utility>

namespace dana::acp {

    namespace {

        // Strip a trailing CR so a CRLF peer is accepted too.
        using dana::text::rstrip_cr;

        [[nodiscard]] json text_content(std::string_view text) {
            return json{
              {"type", "text"},
              {"text",   text},
            };
        }

        [[nodiscard]] json message_chunk(std::string_view kind, std::string_view text, std::string_view message_id) {
            json update{
              {"sessionUpdate",               kind},
              {      "content", text_content(text)},
            };
            if (!message_id.empty()) {
                update["messageId"] = message_id;
            }
            return update;
        }

    } // namespace

    std::string encode(json const& message) {
        std::string out = message.dump();
        out.push_back('\n');
        return out;
    }

    void message_decoder::feed(std::string_view data) {
        m_buffer.append(data);
    }

    std::optional<json> message_decoder::next() {
        if (!m_error.empty()) {
            return std::nullopt;
        }

        for (;;) {
            auto const newline = m_buffer.find('\n');
            if (newline == std::string::npos) {
                if (m_buffer.size() > kMaxMessageSize) {
                    m_error = "ACP: message exceeds the size limit";
                }
                return std::nullopt;
            }
            if (newline > kMaxMessageSize) {
                m_error = "ACP: message exceeds the size limit";
                return std::nullopt;
            }

            std::string const line = m_buffer.substr(0, newline);
            m_buffer.erase(0, newline + 1);

            std::string_view const body = rstrip_cr(line);
            if (body.empty()) {
                // A blank line is a keep-alive, not a message.
                continue;
            }

            json parsed = json::parse(body, nullptr, false);
            if (parsed.is_discarded()) {
                m_error = "ACP: malformed JSON body";
                return std::nullopt;
            }
            return {std::move(parsed)};
        }
    }

    bool message_decoder::failed() const {
        return !m_error.empty();
    }

    std::string const& message_decoder::error() const {
        return m_error;
    }

    json make_request(std::int64_t request_id, std::string_view method, json params) {
        return json{
          {"jsonrpc",             "2.0"},
          {     "id",        request_id},
          { "method",            method},
          { "params", std::move(params)},
        };
    }

    json make_notification(std::string_view method, json params) {
        return json{
          {"jsonrpc",             "2.0"},
          { "method",            method},
          { "params", std::move(params)},
        };
    }

    json make_response(std::int64_t request_id, json result) {
        return json{
          {"jsonrpc",             "2.0"},
          {     "id",        request_id},
          { "result", std::move(result)},
        };
    }

    json make_error_response(std::int64_t request_id, int code, std::string_view message) {
        return json{
          {"jsonrpc", "2.0"},
          {"id", request_id},
          {
           "error", {
              {"code", code},
              {"message", message},
            }, },
        };
    }

    json text_block(std::string_view text) {
        return text_content(text);
    }

    json resource_link_block(std::string_view uri, std::string_view name) {
        return json{
          {"type", "resource_link"},
          { "uri",             uri},
          {"name",            name},
        };
    }

    std::string prompt_text(json const& prompt) {
        if (!prompt.is_array()) {
            return {};
        }
        std::string out;
        for (auto const& block : prompt) {
            if (!block.is_object()) {
                continue;
            }
            std::string const type = block.value("type", std::string{});
            if (type == "text") {
                if (!out.empty()) {
                    out += '\n';
                }
                out += block.value("text", "");
            } else if (type == "resource") {
                auto const resource = block.find("resource");
                if (resource == block.end() || !resource->is_object()) {
                    continue;
                }
                if (!out.empty()) {
                    out += '\n';
                }
                out += resource->value("text", "");
            }
        }
        return out;
    }

    json session_update(std::string_view session_id, json update) {
        return make_notification(
          "session/update",
          json{
            {"sessionId",        session_id},
            {   "update", std::move(update)},
        });
    }

    json user_message_update(std::string_view text, std::string_view message_id) {
        return message_chunk("user_message_chunk", text, message_id);
    }

    json agent_message_update(std::string_view text, std::string_view message_id) {
        return message_chunk("agent_message_chunk", text, message_id);
    }

    json agent_thought_update(std::string_view text, std::string_view message_id) {
        return message_chunk("agent_thought_chunk", text, message_id);
    }

    json chain_script_update(std::string_view text) {
        return message_chunk("chain_script", text, {});
    }

    json chain_context_update(std::string_view text) {
        return message_chunk("chain_context", text, {});
    }

    json chain_output_update(std::string_view text, bool plain, std::string_view message_id, bool folded) {
        json update = message_chunk("chain_output", text, message_id);
        if (plain) {
            update["plain"] = true;
        }
        if (folded) {
            update["folded"] = true;
        }
        return update;
    }

    json
    component_update(std::string_view kind, json const& data, json const& actions, std::string_view id, bool append) {
        json update{
          {"sessionUpdate",                              "component"},
          {         "kind",                                     kind},
          {    "component", data.is_object() ? data : json::object()},
        };
        if (!id.empty()) {
            update["id"] = id;
        }
        if (append) {
            update["append"] = true;
        }
        if (actions.is_object() && !actions.empty()) {
            update["actions"] = actions;
        }
        return update;
    }

    json action_notification(std::string_view session_id, std::string_view token, json const& payload) {
        return make_notification(
          "session/action",
          json{
            {"sessionId", session_id},
            {    "token",      token},
            {  "payload",    payload},
        });
    }

    json agent_changed_update(std::string_view agent) {
        return json{
          {"sessionUpdate", "agent_changed"},
          {        "agent",           agent},
        };
    }

    json session_title_update(std::string_view title, std::string_view source) {
        json update{
          {"sessionUpdate", "session_title"},
          {        "title",           title},
        };
        if (!source.empty()) {
            update["source"] = source;
        }
        return update;
    }

    json tool_call_update(
      std::string_view tool_call_id,
      std::string_view title,
      std::string_view name,
      std::string_view kind,
      std::string_view status,
      json const&      raw_input) {
        json update{
          {"sessionUpdate",  "tool_call"},
          {   "toolCallId", tool_call_id},
          {        "title",        title},
          {         "name",         name},
          {         "kind",         kind},
          {       "status",       status},
        };
        if (!raw_input.is_null()) {
            update["rawInput"] = raw_input;
        }
        return update;
    }

    json tool_call_status_update(
      std::string_view tool_call_id,
      std::string_view status,
      json const&      content,
      std::string_view agent,
      std::int64_t     duration_ms,
      json const&      usage,
      bool             folded,
      int              exit_code) {
        json update{
          {"sessionUpdate", "tool_call_update"},
          {   "toolCallId",       tool_call_id},
          {       "status",             status},
        };
        if (!content.is_null()) {
            update["content"] = content;
        }
        if (!agent.empty()) {
            update["agent"] = agent;
        }
        if (duration_ms >= 0) {
            update["durationMs"] = duration_ms;
        }
        if (usage.is_object() && !usage.empty()) {
            update["usage"] = usage;
        }
        if (folded) {
            update["folded"] = true;
        }
        if (exit_code >= 0) {
            update["exitCode"] = exit_code;
        }
        return update;
    }

    json message_meta_update(
      std::string_view message_id,
      std::string_view agent,
      std::int64_t     duration_ms,
      json const&      usage,
      std::string_view model) {
        json update{
          {"sessionUpdate", "message_meta"},
          {    "messageId",     message_id},
        };
        if (!agent.empty()) {
            update["agent"] = agent;
        }
        if (!model.empty()) {
            update["model"] = model;
        }
        if (duration_ms >= 0) {
            update["durationMs"] = duration_ms;
        }
        if (usage.is_object() && !usage.empty()) {
            update["usage"] = usage;
        }
        return update;
    }

    json session_usage_update(
      std::int64_t     input_tokens,
      std::int64_t     output_tokens,
      std::int64_t     total_tokens,
      std::int64_t     context_tokens,
      std::int64_t     context_limit,
      std::string_view model) {
        json update{
          {"sessionUpdate", "session_usage"},
          {  "inputTokens",    input_tokens},
          { "outputTokens",   output_tokens},
          {  "totalTokens",    total_tokens},
          {"contextTokens",  context_tokens},
          { "contextLimit",   context_limit},
        };
        if (!model.empty()) {
            update["model"] = model;
        }
        return update;
    }

} // namespace dana::acp
