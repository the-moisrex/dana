#include "conversation_store.hpp"

#include "../core/state.hpp"

#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::ai::conversation_store {

    namespace {

        using nlohmann::json;

        bool is_chat_role(std::string_view const role) {
            return role == "user" || role == "assistant";
        }

        std::string content_text(json const& content) {
            if (content.is_string()) {
                return content.get<std::string>();
            }
            if (content.is_array()) {
                std::string out;
                for (auto const& part : content) {
                    if (part.is_string()) {
                        out += part.get<std::string>();
                        continue;
                    }
                    if (!part.is_object()) {
                        continue;
                    }
                    if (part.contains("text") && part["text"].is_string()) {
                        out += part["text"].get<std::string>();
                    }
                }
                return out;
            }
            if (content.is_object() && content.contains("text") && content["text"].is_string()) {
                return content["text"].get<std::string>();
            }
            return {};
        }

        void push_turn(std::vector<turn>& out, std::string_view const role, std::string text) {
            if (!is_chat_role(role) || text.empty()) {
                return;
            }
            out.push_back(turn{.role = std::string(role), .text = std::move(text)});
        }

    } // namespace

    std::vector<turn> turns_from_history(json const& history) {
        std::vector<turn> out;
        if (!history.is_array()) {
            return out;
        }
        for (auto const& entry : history) {
            if (!entry.is_object()) {
                continue;
            }
            push_turn(out, entry.value("role", std::string{}), entry.value("text", std::string{}));
        }
        return out;
    }

    std::vector<turn> turns_from_messages(json const& messages) {
        std::vector<turn> out;
        if (!messages.is_array()) {
            return out;
        }
        for (auto const& message : messages) {
            if (!message.is_object()) {
                continue;
            }
            std::string const role = message.value("role", std::string{});
            if (!is_chat_role(role)) {
                continue;
            }
            std::string text;
            if (message.contains("content")) {
                text = content_text(message["content"]);
            } else if (message.contains("text")) {
                text = content_text(message["text"]);
            }
            push_turn(out, role, std::move(text));
        }
        return out;
    }

    std::vector<turn> turns_from_record(state::conversation_record const& record) {
        auto turns = turns_from_history(record.history);
        if (!turns.empty()) {
            return turns;
        }
        return turns_from_messages(record.messages);
    }

    std::optional<conversation>
    load_provider(std::string_view const provider, bool const global, double const max_age) {
        auto record = global ? state::load(provider, max_age) : state::load_terminal(provider, {}, max_age);
        if (!record) {
            return std::nullopt;
        }
        conversation out;
        out.provider        = std::string(provider);
        out.model           = record->model;
        out.conversation_id = record->conversation_id;
        out.turns           = turns_from_record(*record);
        return out;
    }

    std::optional<conversation> load_session(std::string_view const session_id) {
        std::string error;
        auto        session = dana::state::load_session(session_id, error);
        if (!session) {
            return std::nullopt;
        }

        conversation out;
        out.provider        = session->provider;
        out.model           = session->model;
        out.conversation_id = session->id;

        auto const messages = dana::state::session_messages(session_id, error);
        for (auto const& message : messages) {
            if (!is_chat_role(message.role)) {
                continue;
            }
            json        data = json::parse(message.data, nullptr, false);
            std::string text;
            if (data.is_object()) {
                if (data.contains("text")) {
                    text = content_text(data["text"]);
                } else if (data.contains("content")) {
                    text = content_text(data["content"]);
                }
            }
            push_turn(out.turns, message.role, std::move(text));
        }

        if (out.turns.empty()) {
            json metadata = json::parse(session->metadata, nullptr, false);
            if (metadata.is_object() && metadata.contains("messages")) {
                out.turns = turns_from_messages(metadata["messages"]);
            }
        }
        return out;
    }

} // namespace dana::ai::conversation_store
