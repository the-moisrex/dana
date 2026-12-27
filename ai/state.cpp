#include "state.hpp"

#include "../core/state.hpp"
#include "../runtime/terminal.hpp"
#include "diagnostics.hpp"
#include "transcript.hpp"

#include <algorithm>
#include <chrono>
#include <nlohmann/json.hpp>
#include <string>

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

        json record_to_json(conversation_record const& record) {
            json history = record.history.is_array() ? record.history : json::array();
            if (history.size() > kMaxHistory) {
                json trimmed = json::array();
                for (std::size_t i = history.size() - kMaxHistory; i < history.size(); ++i) {
                    trimmed.push_back(history[i]);
                }
                history = std::move(trimmed);
            }
            return json{
              {"conversation_id",                                                        record.conversation_id               },
              {          "model",                                                                  record.model},
              {        "updated",                                                                 now_seconds()},
              {        "history",                                                            std::move(history)},
              {
               "messages", transcript::trim(record.messages.is_array() ? record.messages : json::array(),       kMaxMessages),
               },
              {         "resume",                    record.resume.is_object() ? record.resume : json::object()                                                                                                               },
              {        "catalog",                                                                record.catalog},
            };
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

        void store(std::string_view provider, std::string_view scope, json const& data) {
            std::string error;
            (void) dana::state::ai_set(provider, scope_key(scope), "conversation", data.dump(), error);
        }

        std::optional<conversation_record>
        read_record(std::string_view provider, std::string_view scope, double max_age) {
            std::string error;
            auto        raw = dana::state::ai_get(provider, scope_key(scope), "conversation", error);
            if (!raw) {
                return std::nullopt;
            }
            json data = json::parse(*raw, nullptr, false);
            if (data.is_discarded() || !data.is_object()) {
                return std::nullopt;
            }
            auto record = record_from_json(data);
            if (max_age > 0 && record.updated > 0 && now_seconds() - record.updated > max_age) {
                return std::nullopt;
            }
            return record;
        }

        void remember_last(std::string_view provider, std::string_view scope) {
            std::string error;
            (void) dana::state::kv_set(last_key("global"), provider, error);
            (void) dana::state::kv_set(last_key(scope), provider, error);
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

    } // namespace

    std::string terminal_scope() {
        return dana::terminal::scope(dana::terminal::current());
    }

    std::optional<conversation_record> load(std::string_view provider, double max_age) {
        return read_record(provider, "global", max_age);
    }

    std::optional<conversation_record>
    load_terminal(std::string_view provider, std::string_view scope, double max_age) {
        return read_record(provider, scope.empty() ? terminal_scope() : scope, max_age);
    }

    conversation_record save(std::string_view provider, conversation_record const& record, std::string_view scope) {
        std::string const actual_scope = scope.empty() ? terminal_scope() : std::string(scope);
        json const        data         = record_to_json(record);
        store(provider, "global", data);
        store(provider, actual_scope, data);
        remember_last(provider, actual_scope);
        return record_from_json(data);
    }

    void clear(std::string_view provider, std::string_view scope) {
        std::string const actual_scope = scope.empty() ? terminal_scope() : std::string(scope);
        std::string       error;
        (void) dana::state::ai_remove(provider, "global", "conversation", error);
        (void) dana::state::ai_remove(provider, scope_key(actual_scope), "conversation", error);
    }

    std::optional<std::map<std::string, conversation_record>> load_debate(text::string_views names, double max_age) {
        std::string error;
        auto        raw = dana::state::ai_get("debate", "global", debate_key(names), error);
        if (!raw) {
            return std::nullopt;
        }
        json data = json::parse(*raw, nullptr, false);
        if (data.is_discarded() || !data.is_object()) {
            return std::nullopt;
        }
        auto const updated = data.value("updated", 0.0);
        if (max_age > 0 && updated > 0 && now_seconds() - updated > max_age) {
            return std::nullopt;
        }
        if (!data.contains("participants") || !data["participants"].is_object()) {
            return std::nullopt;
        }
        std::map<std::string, conversation_record> out;
        for (auto const& [name, value] : data["participants"].items()) {
            if (value.is_object()) {
                out[name] = record_from_json(value);
            }
        }
        return out;
    }

    void save_debate(text::string_views                                names,
                     std::map<std::string, conversation_record> const& participants,
                     std::string_view                                  scope) {
        std::string const actual_scope = scope.empty() ? terminal_scope() : std::string(scope);
        json              records      = json::object();
        for (auto const& [name, record] : participants) {
            records[name] = record_to_json(record);
        }
        json providers = json::array();
        for (auto const name : names) {
            providers.push_back(std::string(name));
        }
        json data{
          {     "updated",        now_seconds()},
          {   "providers", std::move(providers)},
          {"participants",   std::move(records)},
        };

        std::string error;
        (void) dana::state::ai_set("debate", "global", debate_key(names), data.dump(), error);
        for (auto const& [name, record] : participants) {
            store(name, actual_scope, record_to_json(record));
        }
        remember_last("debate", actual_scope);
    }

    void clear_debate(text::string_views names, std::string_view scope) {
        std::string const actual_scope = scope.empty() ? terminal_scope() : std::string(scope);
        std::string       error;
        (void) dana::state::ai_remove("debate", "global", debate_key(names), error);
        for (auto const& name : names) {
            (void) dana::state::ai_remove(name, scope_key(actual_scope), "conversation", error);
        }
    }

} // namespace dana::ai::state
