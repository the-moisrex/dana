#include "session.hpp"

#include "../core/state.hpp"

#include <algorithm>
#include <chrono>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

namespace dana::acp {

    namespace {

        using nlohmann::json;

        bool has_id_character(char const character) {
            return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                   (character >= '0' && character <= '9') || character == '_' || character == '-';
        }

        double now_seconds_double() {
            return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
        }

        std::size_t json_offset(json const& object, char const* key, std::size_t fallback) {
            if (!object.is_object()) {
                return fallback;
            }
            auto const found = object.find(key);
            if (found == object.end()) {
                return fallback;
            }
            if (found->is_number_unsigned()) {
                return found->get<std::size_t>();
            }
            if (found->is_number_integer()) {
                auto const value = found->get<std::int64_t>();
                return value < 0 ? 0 : static_cast<std::size_t>(value);
            }
            return fallback;
        }

        void trim_array(json& array, std::size_t keep) {
            if (!array.is_array() || array.size() <= keep) {
                return;
            }
            array.erase(array.begin() + static_cast<std::ptrdiff_t>(keep), array.end());
        }

        std::string boundary_id_of(session_record const& record, std::size_t boundary) {
            if (!record.turns.is_array() || boundary >= record.turns.size()) {
                return "head";
            }
            auto const& mark = record.turns.at(boundary);
            if (mark.is_object()) {
                std::string const id = mark.value("id", std::string{});
                if (!id.empty()) {
                    return id;
                }
            }
            return "turn_" + std::to_string(boundary);
        }

        // Older records predate `turns`; rebuild boundaries from the user
        // entries in the timeline (preferred) or history. The message offsets
        // are best-effort: they assume one user message per turn.
        void synthesize_boundaries(session_record& record) {
            if (!record.turns.is_array()) {
                record.turns = json::array();
            }
            if (!record.turns.empty()) {
                return;
            }

            struct raw_boundary {
                std::string text;
                std::size_t timeline = 0;
                std::size_t history  = 0;
                std::size_t messages = 0;
            };

            std::vector<raw_boundary> raw;

            auto advance_to_user = [](json const& array, std::size_t& cursor) {
                while (cursor < array.size()) {
                    auto const& entry = array.at(cursor);
                    if (entry.is_object() && entry.value("role", std::string{}) == "user") {
                        break;
                    }
                    ++cursor;
                }
                return cursor;
            };

            if (record.timeline.is_array() && !record.timeline.empty()) {
                std::size_t history_cursor  = 0;
                std::size_t messages_cursor = 0;
                for (std::size_t index = 0; index < record.timeline.size(); ++index) {
                    auto const& item = record.timeline.at(index);
                    if (!item.is_object() || item.value("kind", std::string{}) != "user") {
                        continue;
                    }
                    std::size_t const history_at  = advance_to_user(record.history, history_cursor);
                    std::size_t const messages_at = advance_to_user(record.messages, messages_cursor);
                    raw.push_back({
                      .text     = item.value("text", std::string{}),
                      .timeline = index,
                      .history  = history_at,
                      .messages = messages_at,
                    });
                    if (history_cursor < record.history.size()) {
                        ++history_cursor;
                    }
                    if (messages_cursor < record.messages.size()) {
                        ++messages_cursor;
                    }
                }
            } else if (record.history.is_array()) {
                std::size_t messages_cursor = 0;
                for (std::size_t index = 0; index < record.history.size(); ++index) {
                    auto const& item = record.history.at(index);
                    if (!item.is_object() || item.value("role", std::string{}) != "user") {
                        continue;
                    }
                    std::size_t const messages_at = advance_to_user(record.messages, messages_cursor);
                    raw.push_back({
                      .text     = item.value("text", std::string{}),
                      .timeline = record.timeline.size(),
                      .history  = index,
                      .messages = messages_at,
                    });
                    if (messages_cursor < record.messages.size()) {
                        ++messages_cursor;
                    }
                }
            }

            std::size_t const count = raw.size();
            for (std::size_t index = 0; index < count; ++index) {
                auto const& item = raw.at(index);
                record.turns.push_back(json{
                  {      "id", "legacy_" + std::to_string(index)},
                  {    "text",                         item.text},
                  {      "ts",                                 0},
                  { "history",                      item.history},
                  {"messages",                     item.messages},
                  {"timeline",                     item.timeline},
                });
            }
        }

    } // namespace

    bool valid_session_id(std::string_view id) {
        if (id.empty() || id.size() > 128) {
            return false;
        }
        return std::ranges::all_of(id, has_id_character);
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
          {              "turns",               record.turns},
          {    "fork_session_id",     record.fork_session_id},
          {      "fork_boundary",       record.fork_boundary},
          {       "tokens_total",        record.tokens_total},
          {     "context_tokens",      record.context_tokens},
          {      "context_limit",       record.context_limit},
          {       "title_source",        record.title_source},
          { "title_ai_attempted",  record.title_ai_attempted},
        };

        state::session_record session;
        session.id              = record.id;
        session.kind            = record.kind.empty() ? "tui" : record.kind;
        session.parent_id       = record.parent_id;
        // The lineage column is a foreign key to the source session. If the
        // source was later cleared/removed, keep the provenance in metadata but
        // null the column so re-saving this fork does not fail the constraint.
        std::string stored_fork = record.fork_session_id;
        if (!stored_fork.empty()) {
            std::string ignored;
            if (!state::load_session(stored_fork, ignored)) {
                stored_fork.clear();
            }
        }
        session.fork_session_id = stored_fork;
        session.fork_boundary   = stored_fork.empty() ? std::string{} : record.fork_boundary;
        session.directory       = record.cwd.string();
        session.title           = record.title;
        session.provider        = record.provider;
        session.model           = record.model;
        session.agent           = record.agent;
        session.metadata        = metadata.dump();
        session.tokens_input    = record.tokens_input;
        session.tokens_output   = record.tokens_output;
        session.time_created    = static_cast<std::int64_t>(record.created);
        session.time_updated    = static_cast<std::int64_t>(record.updated);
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
              {"text", turn.value("text", std::string{})},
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
        record.id              = session->id;
        record.kind            = session->kind.empty() ? "tui" : session->kind;
        record.parent_id       = session->parent_id;
        record.fork_session_id = session->fork_session_id.empty() ? metadata.value("fork_session_id", std::string{})
                                                                  : session->fork_session_id;
        record.fork_boundary =
          session->fork_boundary.empty() ? metadata.value("fork_boundary", std::string{}) : session->fork_boundary;
        record.cwd                 = session->directory;
        record.title               = session->title;
        record.title_source        = metadata.value("title_source", std::string{});
        record.title_ai_attempted  = metadata.value("title_ai_attempted", false);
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
        record.turns = metadata.contains("turns") && metadata["turns"].is_array() ? metadata["turns"] : json::array();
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
              {"text", data.value("text", std::string{})},
            };
            if (data.contains("kind")) {
                entry["kind"] = data["kind"];
            }
            if (data.contains("context")) {
                entry["context"] = data["context"];
            }
            record.history.push_back(std::move(entry));
        }
        synthesize_boundaries(record);
        return record;
    }

    bool remove(std::string_view id) {
        if (!valid_session_id(id)) {
            return false;
        }
        std::string error;
        return state::remove_session(id, error);
    }

    std::size_t turn_boundary_count(session_record const& record) {
        return record.turns.is_array() ? record.turns.size() : 0;
    }

    void append_turn_boundary(session_record& record, std::string_view user_text) {
        if (!record.turns.is_array()) {
            record.turns = json::array();
        }
        record.turns.push_back(json{
          {            "id", state::make_id("turn_")},
          {          "text",  std::string(user_text)},
          {            "ts",    state::now_seconds()},
          {       "history",   record.history.size()},
          {      "messages",  record.messages.size()},
          {      "timeline",  record.timeline.size()},
          {  "tokens_input",     record.tokens_input},
          { "tokens_output",    record.tokens_output},
          {  "tokens_total",     record.tokens_total},
          {"context_tokens",   record.context_tokens},
          {   "chain_facts",      record.chain_facts},
        });
    }

    bool truncate_record(session_record& record, std::size_t boundary, std::string& error) {
        if (!record.turns.is_array()) {
            record.turns = json::array();
        }
        if (boundary > record.turns.size()) {
            error = "session: turn boundary out of range";
            return false;
        }
        if (boundary == record.turns.size()) {
            return true;
        }

        auto const& mark = record.turns.at(boundary);
        trim_array(record.history, json_offset(mark, "history", record.history.size()));
        trim_array(record.messages, json_offset(mark, "messages", record.messages.size()));
        trim_array(record.timeline, json_offset(mark, "timeline", record.timeline.size()));
        if (mark.is_object()) {
            auto const restore_int = [&](char const* key, std::int64_t& target) {
                auto const found = mark.find(key);
                if (found != mark.end() && found->is_number_integer()) {
                    target = found->get<std::int64_t>();
                }
            };
            restore_int("tokens_input", record.tokens_input);
            restore_int("tokens_output", record.tokens_output);
            restore_int("tokens_total", record.tokens_total);
            restore_int("context_tokens", record.context_tokens);
            auto const facts = mark.find("chain_facts");
            if (facts != mark.end() && facts->is_object()) {
                record.chain_facts = *facts;
            }
        }
        record.turns.erase(record.turns.begin() + static_cast<std::ptrdiff_t>(boundary), record.turns.end());
        return true;
    }

    bool fork_record(session_record const& source, std::size_t boundary, session_record& out, std::string& error) {
        if (boundary == 0) {
            error = "session: cannot fork before the first turn";
            return false;
        }
        if (boundary > turn_boundary_count(source)) {
            error = "session: turn boundary out of range";
            return false;
        }
        out    = source;
        out.id = state::make_id("sess_");
        out.parent_id.clear();
        out.fork_session_id = source.id;
        out.fork_boundary   = boundary_id_of(source, boundary);
        if (!truncate_record(out, boundary, error)) {
            return false;
        }
        auto const now = now_seconds_double();
        out.created    = now;
        out.updated    = now;
        if (source.title.empty()) {
            out.title = "fork";
        } else {
            out.title = source.title + " (fork)";
        }
        return true;
    }

    bool revert_session(std::string_view id, std::size_t boundary, std::string& error) {
        auto record = load(id, error);
        if (!record) {
            if (error.empty()) {
                error = "session not found: " + std::string(id);
            }
            return false;
        }
        if (!truncate_record(*record, boundary, error)) {
            return false;
        }
        record->updated = now_seconds_double();
        return save(*record, error);
    }

    std::optional<session_record> fork_session(std::string_view id, std::size_t boundary, std::string& error) {
        auto source = load(id, error);
        if (!source) {
            if (error.empty()) {
                error = "session not found: " + std::string(id);
            }
            return std::nullopt;
        }
        session_record out;
        if (!fork_record(*source, boundary, out, error)) {
            return std::nullopt;
        }
        if (!save(out, error)) {
            return std::nullopt;
        }
        return out;
    }

} // namespace dana::acp
