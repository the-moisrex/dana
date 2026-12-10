#include "session.hpp"

#include <cstdlib>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>

namespace dana::acp {

    namespace {

        std::string env_value(char const* name) {
            char const* value = std::getenv(name);
            return (value == nullptr) ? std::string{} : std::string{value};
        }

        bool has_id_character(char const character) {
            return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                   (character >= '0' && character <= '9') || character == '_' || character == '-';
        }

    } // namespace

    std::filesystem::path state_dir() {
        std::string const base = env_value("XDG_STATE_HOME");
        if (!base.empty()) {
            return std::filesystem::path(base) / "prompt" / "acp";
        }
        std::string const home = env_value("HOME");
        return std::filesystem::path(home.empty() ? "/" : home) / ".local" / "state" / "prompt" / "acp";
    }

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

    std::filesystem::path session_path(std::string_view id) {
        return state_dir() / (std::string(id) + ".json");
    }

    bool save(session_record const& record, std::string& error) {
        if (!valid_session_id(record.id)) {
            error = "ACP: invalid session id";
            return false;
        }

        std::error_code ec;
        auto const      path = session_path(record.id);
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            error = "ACP: could not create the session directory: " + ec.message();
            return false;
        }

        nlohmann::json data{
          {            "version",                          1},
          {                 "id",                  record.id},
          {                "cwd",        record.cwd.string()},
          {           "provider",            record.provider},
          {              "model",               record.model},
          {            "history",             record.history},
          {           "messages",            record.messages},
          {        "chain_facts",         record.chain_facts},
          {"catalog_fingerprint", record.catalog_fingerprint},
          {            "created",             record.created},
          {            "updated",             record.updated},
        };

        auto const temporary = path.string() + ".tmp";
        {
            std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
            if (!stream) {
                error = "ACP: could not write the session file";
                return false;
            }
            stream << data.dump();
        }
        std::filesystem::rename(temporary, path, ec);
        if (ec) {
            error = "ACP: could not save the session: " + ec.message();
            return false;
        }
        return true;
    }

    std::optional<session_record> load(std::string_view id, std::string& error) {
        if (!valid_session_id(id)) {
            error = "ACP: invalid session id";
            return std::nullopt;
        }

        std::ifstream stream(session_path(id), std::ios::binary);
        if (!stream) {
            return std::nullopt;
        }
        nlohmann::json data = nlohmann::json::parse(stream, nullptr, false);
        if (data.is_discarded() || !data.is_object()) {
            error = "ACP: malformed session file";
            return std::nullopt;
        }

        session_record record;
        record.id                  = data.value("id", std::string(id));
        record.cwd                 = data.value("cwd", std::string{});
        record.provider            = data.value("provider", std::string{});
        record.model               = data.value("model", std::string{});
        record.history             = data.contains("history") ? data["history"] : nlohmann::json::array();
        record.messages            = data.contains("messages") ? data["messages"] : nlohmann::json::array();
        record.chain_facts         = data.contains("chain_facts") ? data["chain_facts"] : nlohmann::json::object();
        record.catalog_fingerprint = data.value("catalog_fingerprint", std::string{});
        record.created             = data.value("created", 0.0);
        record.updated             = data.value("updated", 0.0);
        if (!record.history.is_array() || !record.messages.is_array()) {
            error = "ACP: malformed session transcript";
            return std::nullopt;
        }
        return record;
    }

    bool remove(std::string_view id) {
        if (!valid_session_id(id)) {
            return false;
        }
        std::error_code ec;
        return std::filesystem::remove(session_path(id), ec);
    }

} // namespace dana::acp
