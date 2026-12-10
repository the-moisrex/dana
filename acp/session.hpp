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
        std::string           provider;
        std::string           model;
        nlohmann::json        history  = nlohmann::json::array();
        nlohmann::json        messages = nlohmann::json::array();
        // Chain-mode facts that must survive a `session/load` (currently the
        // `.spp` symbol list and emitted ranges), as a key/value object.
        nlohmann::json chain_facts     = nlohmann::json::object();
        std::string    catalog_fingerprint;
        double         created = 0;
        double         updated = 0;
    };

    // `$XDG_STATE_HOME/prompt/acp`, or `~/.local/state/prompt/acp`.
    [[nodiscard]] std::filesystem::path state_dir();

    // A session id is an opaque token from the client; reject separators and
    // dot-dot so a load can never escape the state directory.
    [[nodiscard]] bool valid_session_id(std::string_view id);

    [[nodiscard]] std::filesystem::path session_path(std::string_view id);

    // Atomic save (write a temporary, then rename). Returns false with `error`
    // when the record cannot be written.
    [[nodiscard]] bool save(session_record const& record, std::string& error);

    // Nullopt with an empty `error` means the session does not exist.
    [[nodiscard]] std::optional<session_record> load(std::string_view id, std::string& error);

    [[nodiscard]] bool remove(std::string_view id);

} // namespace dana::acp
