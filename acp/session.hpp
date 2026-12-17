#pragma once

// Durable ACP sessions (Phase 8B). A session record holds the provider
// transcript, the replay history, and the workspace it was created for, so
// `session/load` can restore the conversation after a restart.

#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>

namespace dana::acp {

    struct [[nodiscard]] session_record {
        std::string           id;
        std::filesystem::path cwd;
        std::string           title;
        std::string           provider;
        std::string           model;
        std::string           agent    = "build";
        nlohmann::json        history  = nlohmann::json::array();
        nlohmann::json        messages = nlohmann::json::array();
        // Display timeline for the TUI: user/assistant/output/thought/tool
        // entries in the order they happened. Kept separate from `history` and
        // `messages` so provider replay stays clean while reloading shows the
        // same tool calls and edits the live view did.
        nlohmann::json timeline        = nlohmann::json::array();
        // Chain-mode facts that must survive a `session/load` (currently the
        // `.spp` symbol list and emitted ranges), as a key/value object.
        nlohmann::json chain_facts     = nlohmann::json::object();
        std::string    catalog_fingerprint;
        // Cumulative token usage and the latest context-window reading, so the
        // TUI status bar survives a reload. `context_limit == 0` means unknown.
        std::int64_t tokens_input   = 0;
        std::int64_t tokens_output  = 0;
        std::int64_t tokens_total   = 0;
        std::int64_t context_tokens = 0;
        std::int64_t context_limit  = 0;
        double       created        = 0;
        double       updated        = 0;
    };

    // A session id is an opaque token from the client; reject separators and
    // dot-dot so a load can never escape the store.
    [[nodiscard]] bool valid_session_id(std::string_view id);

    // Persist the whole record into the unified session store (dana.db).
    [[nodiscard]] bool save(session_record const& record, std::string& error);

    // Nullopt with an empty `error` means the session does not exist.
    [[nodiscard]] std::optional<session_record> load(std::string_view id, std::string& error);

    [[nodiscard]] bool remove(std::string_view id);

} // namespace dana::acp
