#include "chain_session.hpp"

#include "../core/hash.hpp"
#include "../core/state.hpp"

#include <chrono>
#include <format>
#include <nlohmann/json.hpp>
#include <string>

namespace dana::chain_session {

    namespace {

        using nlohmann::json;

        std::string directory_text(std::filesystem::path const& cwd) {
            return cwd.empty() ? std::string{} : cwd.lexically_normal().string();
        }

        std::string storage_key(terminal::id const& who, std::filesystem::path const& cwd) {
            auto const directory = directory_text(cwd);
            auto const digest    = std::format("{:08x}", hash::fnv1a_32(directory));
            return "chain/terminal/" + terminal::scope(who) + "/" + digest;
        }

        double now_seconds() {
            return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
        }

    } // namespace

    std::optional<state> load(terminal::id const& who, std::filesystem::path const& cwd) {
        std::string error;
        auto        raw = dana::state::kv_get(storage_key(who, cwd), error);
        if (!raw) {
            return std::nullopt;
        }
        auto data = json::parse(*raw, nullptr, false);
        if (data.is_discarded() || !data.is_object()) {
            return std::nullopt;
        }
        // The digest is only a short key; verify the directory it was saved for
        // so a hash collision cannot leak another project's context here.
        auto const directory = directory_text(cwd);
        if (data.contains("cwd") && data["cwd"].is_string() && data["cwd"].get<std::string>() != directory) {
            return std::nullopt;
        }
        state out;
        out.session_id = data.value("session_id", std::string{});
        out.actor      = data.value("actor", std::string{});
        out.answer     = data.value("answer", std::string{});
        out.context    = data.value("context", std::string{});
        out.updated    = data.value("updated", 0.0);
        return out;
    }

    void save(terminal::id const& who, std::filesystem::path const& cwd, state const& value) {
        if (value.session_id.empty() && value.actor.empty() && value.answer.empty() && value.context.empty()) {
            return;
        }
        auto const data = json{
          {"session_id",    value.session_id},
          {     "actor",         value.actor},
          {    "answer",        value.answer},
          {   "context",       value.context},
          {       "cwd", directory_text(cwd)},
          {   "updated",       now_seconds()},
        };
        std::string error;
        (void) dana::state::kv_set(storage_key(who, cwd), data.dump(), error);
    }

    void clear(terminal::id const& who, std::filesystem::path const& cwd) {
        std::string error;
        (void) dana::state::kv_remove(storage_key(who, cwd), error);
    }

} // namespace dana::chain_session
