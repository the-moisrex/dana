#include "state.hpp"

#include "../core/state.hpp"
#include "../runtime/terminal.hpp"
#include "diagnostics.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::ai::state {

    namespace {

        using nlohmann::json;

        double now_seconds() {
            return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
        }

        // "global" or "terminal/<scope>". The split mirrors the old file layout
        // so a terminal conversation still shadows the global one.
        std::string scope_key(std::string_view scope) {
            if (scope.empty() || scope == "global") {
                return "global";
            }
            return "terminal/" + std::string(scope);
        }

        std::string last_key(std::string_view scope) {
            return "ai/last/" + scope_key(scope);
        }

        // Provider conversations are ordinary sessions with kind "ai". The
        // deterministic id keeps global and per-terminal scopes separate while
        // making every save an upsert of the same row.
        std::string session_id(std::string_view provider, std::string_view scope) {
            return "ai/" + std::string(provider) + "/" + std::string(scope);
        }

        std::string debate_key(text::string_views names) {
            std::vector<std::string> sorted_names{names.begin(), names.end()};
            std::ranges::sort(sorted_names);
            std::string key = "debate";
            for (auto const& name : sorted_names) {
                key += '-';
                key += name;
            }
            return key;
        }

        std::string debate_session_id(text::string_views names) {
            return "ai/debate/" + debate_key(names);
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
                    if (part.is_object() && part.contains("text") && part["text"].is_string()) {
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

        bool uses_structured_transcript(conversation_record const& record) {
            return record.messages.is_array() && !record.messages.empty();
        }

        json metadata_for(std::string_view           provider,
                          std::string_view           scope,
                          conversation_record const& record,
                          double                     updated) {
            return json{
              {"provider", provider},
              {"scope", scope},
              {"transcript", uses_structured_transcript(record) ? "messages" : "history"},
              {
               "provider_state", {
                  {"conversation_id", record.conversation_id},
                  {"resume", record.resume.is_object() ? record.resume : json::object()},
                  {"catalog", record.catalog},
                  {"updated", updated},
                }, },
            };
        }

        std::vector<dana::state::message_record>
        transcript_rows(std::string_view const sid, conversation_record const& record, std::int64_t const now) {
            bool const                               structured = uses_structured_transcript(record);
            json const&                              source     = structured ? record.messages : record.history;
            std::vector<dana::state::message_record> rows;
            if (!source.is_array()) {
                return rows;
            }
            rows.reserve(source.size());
            std::size_t index = 0;
            for (auto const& entry : source) {
                if (!entry.is_object()) {
                    continue;
                }
                dana::state::message_record message;
                message.id         = std::string(sid) + "-m" + std::to_string(index);
                message.session_id = std::string(sid);
                message.role       = entry.value("role", "");
                message.seq        = static_cast<std::int64_t>(index);
                if (structured) {
                    message.data = entry.dump();
                } else {
                    json payload{
                      {"text", entry.value("text", "")},
                    };
                    if (entry.contains("kind")) {
                        payload["kind"] = entry["kind"];
                    }
                    if (entry.contains("context")) {
                        payload["context"] = entry["context"];
                    }
                    message.data = payload.dump();
                }
                message.time_created = now;
                message.time_updated = now;
                rows.push_back(std::move(message));
                ++index;
            }
            return rows;
        }

        void write_provider(std::string_view           provider,
                            std::string_view           scope,
                            conversation_record const& record,
                            double                     updated) {
            std::string const sid = session_id(provider, scope);
            auto const        now = static_cast<std::int64_t>(updated);

            dana::state::session_record session;
            session.id           = sid;
            session.kind         = "ai";
            session.provider     = std::string(provider);
            session.model        = record.model;
            session.metadata     = metadata_for(provider, scope, record, updated).dump();
            session.time_created = now;
            session.time_updated = now;

            std::string error;
            if (!dana::state::create_session(session, error)) {
                return;
            }
            (void) dana::state::replace_messages(sid, transcript_rows(sid, record, now), error);
        }

        std::optional<conversation_record>
        read_record(std::string_view provider, std::string_view scope, double max_age) {
            std::string error;
            auto const  sid     = session_id(provider, scope);
            auto        session = dana::state::load_session(sid, error);
            if (!session) {
                return std::nullopt;
            }
            json metadata = json::parse(session->metadata, nullptr, false);
            if (metadata.is_discarded() || !metadata.is_object()) {
                metadata = json::object();
            }
            json provider_state =
              metadata.contains("provider_state") && metadata["provider_state"].is_object()
                ? metadata["provider_state"]
                : json::object();

            conversation_record record;
            record.conversation_id = provider_state.value("conversation_id", "");
            record.model           = session->model;
            record.updated         = provider_state.value("updated", static_cast<double>(session->time_updated));
            record.resume          = provider_state.contains("resume") ? provider_state["resume"] : json::object();
            record.catalog         = provider_state.value("catalog", "");

            std::string const transcript = metadata.value("transcript", "history");
            auto const        messages   = dana::state::session_messages(sid, error);
            if (transcript == "messages") {
                record.messages = json::array();
                record.history  = json::array();
                for (auto const& message : messages) {
                    json data = json::parse(message.data, nullptr, false);
                    if (data.is_discarded() || !data.is_object()) {
                        continue;
                    }
                    record.messages.push_back(data);
                    std::string const role = message.role;
                    if (role == "user" || role == "assistant") {
                        std::string const text =
                          data.contains("content") ? content_text(data["content"]) : std::string{};
                        if (!text.empty()) {
                            record.history.push_back({
                              {"role", role},
                              {"text", text},
                            });
                        }
                    }
                }
            } else {
                record.history  = json::array();
                record.messages = json::array();
                for (auto const& message : messages) {
                    json data = json::parse(message.data, nullptr, false);
                    if (data.is_discarded() || !data.is_object()) {
                        data = json::object();
                    }
                    json entry{
                      {"role", message.role},
                      {"text", data.value("text", "")},
                    };
                    if (data.contains("kind")) {
                        entry["kind"] = data["kind"];
                    }
                    if (data.contains("context")) {
                        entry["context"] = data["context"];
                    }
                    record.history.push_back(std::move(entry));
                }
            }

            if (max_age > 0 && record.updated > 0 && now_seconds() - record.updated > max_age) {
                return std::nullopt;
            }
            return record;
        }

        conversation_record record_from_json(json const& data) {
            conversation_record record;
            if (!data.is_object()) {
                return record;
            }
            record.conversation_id = data.value("conversation_id", "");
            record.model           = data.value("model", "");
            record.updated         = data.value("updated", 0.0);
            record.history         = data.contains("history") ? data["history"] : json::array();
            record.messages        = data.contains("messages") ? data["messages"] : json::array();
            record.resume          = data.contains("resume") ? data["resume"] : json::object();
            record.catalog         = data.value("catalog", "");
            return record;
        }

        void remember_last(std::string_view provider, std::string_view scope) {
            std::string error;
            (void) dana::state::kv_set(last_key("global"), provider, error);
            (void) dana::state::kv_set(last_key(scope), provider, error);
        }

    } // namespace

    std::string terminal_scope() {
        return dana::terminal::scope(dana::terminal::current());
    }

    std::optional<conversation_record> load(std::string_view provider, double max_age) {
        return read_record(provider, "global", max_age);
    }

    std::optional<conversation_record>
    load_terminal(std::string_view provider, std::string_view scope, double max_age) {
        return read_record(provider, scope_key(scope.empty() ? terminal_scope() : scope), max_age);
    }

    conversation_record save(std::string_view provider, conversation_record const& record, std::string_view scope) {
        std::string const actual_scope = scope.empty() ? terminal_scope() : std::string(scope);
        double const      updated      = now_seconds();
        write_provider(provider, "global", record, updated);
        write_provider(provider, scope_key(actual_scope), record, updated);
        remember_last(provider, actual_scope);

        conversation_record stored = record;
        stored.updated             = updated;
        return stored;
    }

    void clear(std::string_view provider, std::string_view scope) {
        std::string const actual_scope = scope.empty() ? terminal_scope() : std::string(scope);
        std::string       error;
        (void) dana::state::remove_session(session_id(provider, "global"), error);
        (void) dana::state::remove_session(session_id(provider, scope_key(actual_scope)), error);
    }

    std::optional<std::map<std::string, conversation_record>> load_debate(text::string_views names, double max_age) {
        std::string error;
        auto const  sid     = debate_session_id(names);
        auto        session = dana::state::load_session(sid, error);
        if (!session) {
            return std::nullopt;
        }
        json metadata = json::parse(session->metadata, nullptr, false);
        if (metadata.is_discarded() || !metadata.is_object()) {
            return std::nullopt;
        }
        auto const updated = metadata.value("updated", static_cast<double>(session->time_updated));
        if (max_age > 0 && updated > 0 && now_seconds() - updated > max_age) {
            return std::nullopt;
        }
        std::map<std::string, conversation_record> out;

        // Migrated rows carry their participant records inline; newer rows
        // point at the participant provider sessions in the same scope.
        if (metadata.contains("participants") && metadata["participants"].is_object()) {
            for (auto const& [name, value] : metadata["participants"].items()) {
                if (value.is_object()) {
                    out[name] = record_from_json(value);
                }
            }
            return out;
        }

        std::string const scope = scope_key(metadata.value("scope", ""));
        if (metadata.contains("providers") && metadata["providers"].is_array()) {
            for (auto const& name : metadata["providers"]) {
                if (!name.is_string()) {
                    continue;
                }
                auto const provider = name.get<std::string>();
                if (auto record = read_record(provider, scope, max_age)) {
                    out[provider] = *record;
                }
            }
        }
        return out;
    }

    void save_debate(text::string_views                                names,
                     std::map<std::string, conversation_record> const& participants,
                     std::string_view                                  scope) {
        std::string const actual_scope = scope.empty() ? terminal_scope() : std::string(scope);
        double const      updated      = now_seconds();
        for (auto const& [name, record] : participants) {
            write_provider(name, scope_key(actual_scope), record, updated);
        }
        json providers = json::array();
        for (auto const name : names) {
            providers.push_back(std::string(name));
        }
        json metadata{
          {  "updated",              updated},
          {"providers", std::move(providers)},
          {    "scope",         actual_scope},
        };

        dana::state::session_record session;
        session.id           = debate_session_id(names);
        session.kind         = "ai-debate";
        session.provider     = "debate";
        session.metadata     = metadata.dump();
        session.time_created = static_cast<std::int64_t>(updated);
        session.time_updated = static_cast<std::int64_t>(updated);

        std::string error;
        (void) dana::state::create_session(session, error);
        remember_last("debate", actual_scope);
    }

    void clear_debate(text::string_views names, std::string_view scope) {
        std::string const actual_scope = scope.empty() ? terminal_scope() : std::string(scope);
        std::string       error;
        (void) dana::state::remove_session(debate_session_id(names), error);
        for (auto const name : names) {
            (void) dana::state::remove_session(session_id(name, scope_key(actual_scope)), error);
        }
    }

} // namespace dana::ai::state
