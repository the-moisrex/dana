#include "session.hpp"

#include "../core/state.hpp"

#include <nlohmann/json.hpp>
#include <string>
#include <utility>

namespace dana::acp {

    namespace {

        using nlohmann::json;

        bool has_id_character(char const character) {
            return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                   (character >= '0' && character <= '9') || character == '_' || character == '-';
        }

    } // namespace

    bool valid_session_id(std::string_view id) {
        if (id.empty() || id.size() > 128) {
            return false;
        }
        for (char const character : id) {
            if (!has_id_character(character)) {
                return false;
            }
        }
        return true;
    }

    bool save(session_record const& record, std::string& error) {
        if (!valid_session_id(record.id)) {
            error = "ACP: invalid session id";
            return false;
        }

        // A session with no conversation content is not worth storing. New tabs
        // are created eagerly by the client, so without this guard every opened
        // tab would leave an empty row behind. Dropping any stale row also makes
        // `session/reset` remove the session instead of persisting an empty one.
        if (record.history.empty() && record.messages.empty() && record.timeline.empty()) {
            return state::remove_session(record.id, error);
        }

        // The provider transcript and chain facts are opaque to the rest of the
        // store, so they live in the session metadata; the user/assistant history
        // is projected into `message` rows so the TUI can list and preview it.
        json metadata{
          {"catalog_fingerprint", record.catalog_fingerprint},
          {            "created",             record.created},
          {            "updated",             record.updated},
          {        "chain_facts",         record.chain_facts},
          {           "messages",            record.messages},
          {           "timeline",            record.timeline},
          {       "tokens_total",        record.tokens_total},
          {     "context_tokens",      record.context_tokens},
          {      "context_limit",       record.context_limit},
        };

        state::session_record session;
        session.id            = record.id;
        session.kind          = "tui";
        session.directory     = record.cwd.string();
        session.title         = record.title;
        session.provider      = record.provider;
        session.model         = record.model;
        session.agent         = record.agent;
        session.metadata      = metadata.dump();
        session.tokens_input  = record.tokens_input;
        session.tokens_output = record.tokens_output;
        session.time_created  = static_cast<std::int64_t>(record.created);
        session.time_updated  = static_cast<std::int64_t>(record.updated);
        if (!state::create_session(session, error)) {
            return false;
        }

        std::vector<state::message_record> messages;
        messages.reserve(record.history.size());
        std::size_t index = 0;
        for (auto const& turn : record.history) {
            if (!turn.is_object()) {
                continue;
            }
            state::message_record message;
            message.id         = record.id + "-m" + std::to_string(index);
            message.session_id = record.id;
            message.role       = turn.value("role", std::string{});
            message.seq        = static_cast<std::int64_t>(index);
            json data{
              {"text", turn.value("text", std::string{})}
            };
            if (turn.contains("kind")) {
                data["kind"] = turn["kind"];
            }
            if (turn.contains("context")) {
                data["context"] = turn["context"];
            }
            message.data         = data.dump();
            message.time_created = session.time_updated;
            message.time_updated = session.time_updated;
            messages.push_back(std::move(message));
            ++index;
        }
        return state::replace_messages(record.id, messages, error);
    }

    std::optional<session_record> load(std::string_view id, std::string& error) {
        if (!valid_session_id(id)) {
            error = "ACP: invalid session id";
            return std::nullopt;
        }

        auto session = state::load_session(id, error);
        if (!session) {
            return std::nullopt;
        }

        json metadata = json::parse(session->metadata, nullptr, false);
        if (metadata.is_discarded() || !metadata.is_object()) {
            metadata = json::object();
        }

        session_record record;
        record.id                  = session->id;
        record.cwd                 = session->directory;
        record.title               = session->title;
        record.provider            = session->provider;
        record.model               = session->model;
        record.agent               = session->agent.empty() ? "build" : session->agent;
        record.catalog_fingerprint = metadata.value("catalog_fingerprint", std::string{});
        record.created             = metadata.value("created", 0.0);
        record.updated             = metadata.value("updated", 0.0);
        record.chain_facts         = metadata.contains("chain_facts") && metadata["chain_facts"].is_object()
                                       ? metadata["chain_facts"]
                                       : json::object();
        record.messages =
          metadata.contains("messages") && metadata["messages"].is_array() ? metadata["messages"] : json::array();
        record.timeline =
          metadata.contains("timeline") && metadata["timeline"].is_array() ? metadata["timeline"] : json::array();
        record.tokens_input   = session->tokens_input;
        record.tokens_output  = session->tokens_output;
        record.tokens_total   = metadata.value("tokens_total", record.tokens_input + record.tokens_output);
        record.context_tokens = metadata.value("context_tokens", std::int64_t{0});
        record.context_limit  = metadata.value("context_limit", std::int64_t{0});

        auto const messages = state::session_messages(id, error);
        record.history      = json::array();
        for (auto const& message : messages) {
            json data = json::parse(message.data, nullptr, false);
            if (data.is_discarded() || !data.is_object()) {
                data = json::object();
            }
            json entry{
              {"role", message.role},
              {"text", data.value("text", std::string{})}
            };
            if (data.contains("kind")) {
                entry["kind"] = data["kind"];
            }
            if (data.contains("context")) {
                entry["context"] = data["context"];
            }
            record.history.push_back(std::move(entry));
        }
        return record;
    }

    bool remove(std::string_view id) {
        if (!valid_session_id(id)) {
            return false;
        }
        std::string error;
        return state::remove_session(id, error);
    }

} // namespace dana::acp
