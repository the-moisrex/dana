#pragma once

// Saved conversations for -c / -i / --reply. Every provider keeps the id of
// its most recent conversation (plus an opaque resume object) and a trimmed
// transcript in the unified dana.db store (core/state), under the
// `ai_conversation` table. The same record is mirrored per terminal scope, and
// a key/value entry names the provider that talked most recently there.

#include "../core/strings.hpp"

#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dana::ai::state {

    /// How many transcript entries to keep alongside the id.
    inline constexpr std::size_t kMaxHistory = 20;

    /// How many structured (API) messages to keep. A turn is two or three
    /// messages (user, assistant, tool), so this is roughly kMaxHistory turns.
    inline constexpr std::size_t kMaxMessages = 60;

    /// A saved conversation older than this is ignored by --continue.
    inline constexpr double kMaxAge = 7 * 24 * 3600;

    struct [[nodiscard]] conversation_record {
        std::string    conversation_id;
        std::string    model;
        double         updated  = 0;
        nlohmann::json history  = nlohmann::json::array();
        // Canonical structured transcript for API providers (assistant
        // `tool_calls` + `role: tool` results). Empty for web/chat sessions,
        // which replay `history` instead. Old records load without it.
        nlohmann::json messages = nlohmann::json::array();
        nlohmann::json resume   = nlohmann::json::object();
        // Fingerprint of the text tool catalog the session last received. Empty
        // for a fresh session or a provider that has no text catalog.
        std::string catalog;
    };

    // The current terminal's state scope (see dana::terminal::scope).
    std::string terminal_scope();

    std::optional<conversation_record> load(std::string_view provider, double max_age = kMaxAge);
    std::optional<conversation_record>
    load_terminal(std::string_view provider, std::string_view scope = {}, double max_age = kMaxAge);

    // Persist a conversation (best effort) and return the stored record.
    conversation_record save(std::string_view provider, conversation_record const& record, std::string_view scope = {});

    // Forget a provider's conversation (global and this terminal).
    void clear(std::string_view provider, std::string_view scope = {});

    // The stored debate between `names` (order-insensitive).
    std::optional<std::map<std::string, conversation_record>> load_debate(
      text::string_views names,
      double             max_age = kMaxAge);
    void save_debate(text::string_views                                names,
                     std::map<std::string, conversation_record> const& participants,
                     std::string_view                                  scope = {});
    void clear_debate(text::string_views names, std::string_view scope = {});

} // namespace dana::ai::state
