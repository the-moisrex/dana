#include "transcript.hpp"

#include <unordered_set>
#include <utility>

namespace dana::ai::transcript {

    namespace {

        using nlohmann::json;

        bool is_tool(json const& message) {
            return message.is_object() && message.value("role", "") == "tool";
        }

        // The call ids advertised by an assistant message, or empty when it has
        // no `tool_calls`.
        std::vector<std::string> call_ids(json const& message) {
            std::vector<std::string> ids;
            if (!message.is_object() || !message.contains("tool_calls") || !message["tool_calls"].is_array()) {
                return ids;
            }
            for (auto const& call : message["tool_calls"]) {
                if (call.is_object()) {
                    auto const id = call.value("id", "");
                    if (!id.empty()) {
                        ids.push_back(id);
                    }
                }
            }
            return ids;
        }

    } // namespace

    bool is_structured(json const& messages) {
        if (!messages.is_array()) {
            return false;
        }
        for (auto const& message : messages) {
            if (!message.is_object() || !message.contains("role") || !message["role"].is_string()) {
                return false;
            }
        }
        return true;
    }

    json repair(json messages) {
        if (!messages.is_array()) {
            return json::array();
        }
        json out = json::array();
        for (std::size_t index = 0; index < messages.size(); ++index) {
            out.push_back(messages[index]);
            auto const ids = call_ids(messages[index]);
            if (ids.empty()) {
                continue;
            }
            // Consume the tool messages that answer this assistant turn. They
            // must stay directly after it, so copy them through in order.
            std::unordered_set<std::string> answered;
            std::size_t                     next = index + 1;
            while (next < messages.size() && is_tool(messages[next])) {
                out.push_back(messages[next]);
                answered.insert(messages[next].value("tool_call_id", ""));
                ++next;
            }
            for (auto const& id : ids) {
                if (!answered.contains(id)) {
                    out.push_back({
                      {        "role",                                      "tool"},
                      {"tool_call_id",                                          id},
                      {     "content", "[interrupted: this call did not complete]"},
                    });
                }
            }
            index = next - 1;
        }
        return out;
    }

    json trim(json messages, std::size_t max) {
        if (!messages.is_array() || messages.size() <= max) {
            return messages;
        }
        if (max == 0) {
            return json::array();
        }
        std::size_t start = messages.size() - max;
        // A `role: tool` result without its assistant call would be rejected by
        // the provider, so begin at the first non-tool message.
        while (start < messages.size() && is_tool(messages[start])) {
            ++start;
        }
        json out = json::array();
        for (; start < messages.size(); ++start) {
            out.push_back(messages[start]);
        }
        return out;
    }

    std::vector<std::string> answered_call_ids(json const& messages) {
        std::vector<std::string> ids;
        if (!messages.is_array()) {
            return ids;
        }
        for (auto const& message : messages) {
            if (is_tool(message)) {
                auto const id = message.value("tool_call_id", "");
                if (!id.empty()) {
                    ids.push_back(id);
                }
            }
        }
        return ids;
    }

} // namespace dana::ai::transcript
