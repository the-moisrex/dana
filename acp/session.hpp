#pragma once

// Durable ACP sessions (Phase 8B). A session record holds the provider
// transcript, the replay history, and the workspace it was created for, so
// `session/load` can restore the conversation after a restart.

#include <cstddef>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>

namespace dana::acp {

    struct [[nodiscard]] session_record {
        std::string           id;
        std::string           kind = "tui";
        std::string           parent_id;
        std::string           fork_session_id;
        std::string           fork_boundary;
        std::filesystem::path cwd;
        std::string           title;
        // Where the title came from: "offline", "ai" or "user" (empty for
        // legacy records). `title_ai_attempted` stops a failed AI attempt from
        // being retried on every turn.
        std::string    title_source;
        bool           title_ai_attempted = false;
        std::string    provider;
        std::string    model;
        std::string    agent       = "build";
        nlohmann::json history     = nlohmann::json::array();
        nlohmann::json messages    = nlohmann::json::array();
        // Display timeline for the TUI: user/assistant/output/thought/tool
        // entries in the order they happened. Kept separate from `history` and
        // `messages` so provider replay stays clean while reloading shows the
        // same tool calls and edits the live view did.
        nlohmann::json timeline    = nlohmann::json::array();
        // Turn boundaries: one entry per user submission, recording the array
        // offsets and state at the start of the turn. Revert and fork cut the
        // conversation at one of these boundaries.
        nlohmann::json turns       = nlohmann::json::array();
        // Chain-mode facts that must survive a `session/load` (currently the
        // `.symbol` symbol list and emitted ranges), as a key/value object.
        nlohmann::json chain_facts = nlohmann::json::object();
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

    // ---- turn boundaries ---------------------------------------------------

    // Number of usable turn boundaries in the record.
    [[nodiscard]] std::size_t turn_boundary_count(session_record const& record);

    // Record the start of a new turn. Captures the current array sizes and
    // chain/usage state so the turn can be reverted or forked later.
    void append_turn_boundary(session_record& record, std::string_view user_text);

    // Cut `record` back to the start of turn `boundary` (0-based): keep turns
    // [0, boundary), drop everything from that turn onward. `boundary` equal to
    // turn_boundary_count() is a no-op.
    [[nodiscard]] bool truncate_record(session_record& record, std::size_t boundary, std::string& error);

    // Copy the prefix [0, boundary) of `source` into a new session record with
    // fork provenance. `boundary` must be at least 1.
    [[nodiscard]] bool
    fork_record(session_record const& source, std::size_t boundary, session_record& out, std::string& error);

    // Store-level operations shared by the ACP agent and the prompt tools.
    [[nodiscard]] bool revert_session(std::string_view id, std::size_t boundary, std::string& error);
    [[nodiscard]] std::optional<session_record>
    fork_session(std::string_view id, std::size_t boundary, std::string& error);

} // namespace dana::acp
