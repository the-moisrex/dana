#pragma once

// The setup half of an AI sink, shared by `.ai.<provider>` and `.ai.loop`:
// parse the provider's arguments, resolve the browser session and model, open
// the conversation and persist it afterwards. The plain sink runs one turn; the
// loop runs many on the same conversation.

#include "../core/strings.hpp"
#include "cli.hpp"
#include "providers/provider.hpp"

#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace dana::ai {

    // Parsed but not opened: cheap, no session or network access. `--print-prompt`,
    // `--list` and `--print-session` are answered from this alone.
    struct [[nodiscard]] sink_setup {
        std::string label; // the provider name as the user wrote it ("gap")
        std::string canonical;
        provider*   instance = nullptr;
        cli_options options;
        // Native tool definitions for an API provider. Empty for a plain sink or
        // a provider without native tool support.
        std::vector<nlohmann::json> tools;
        std::string                 tool_choice;
    };

    // Throws usage_error/soft_error exactly as the plain sink does.
    [[nodiscard]] sink_setup prepare_sink(std::string_view provider_name, text::string_views args);

    struct [[nodiscard]] sink_session {
        std::string                   label;
        std::string                   canonical; // todo: not a descriptive variable name
        std::string                   scope; // todo: not sure what this is! either add docstring, or optimize
        provider*                     instance = nullptr;
        std::unique_ptr<conversation> chat;
        cli_options                   options;
        // The resolved browser session, kept so the summarizer can open a
        // throwaway conversation on the same provider without reloading it.
        session::match match;
    };

    // Load the session, resolve the model and open the conversation.
    sink_session open_sink_session(sink_setup setup);

    // The per-turn options: terminal rendering, thinking, prompt-file handling and
    // the first-turn attachments.
    turn_options make_turn_options(cli_options const& options, conversation const& chat);

    // Persist the conversation under the provider's terminal scope, so `-c` and
    // `.ai.reply` continue it.
    void save_sink_state(sink_session const& session);

    // Build the LLM summarizer compaction uses when the context window is
    // running out. It opens a throwaway conversation on the same provider/model
    // (no tools) and returns the model's summary, or an empty string on failure.
    [[nodiscard]] std::function<std::string(std::string_view)> make_summarizer(
      provider&             instance,
      session::match const& match,
      std::string_view      model,
      std::size_t           context_tokens,
      std::size_t           reserved_completion);

    // The sink-session form. Empty for web/chat sessions, which keep their own
    // history and are turn-capped instead.
    [[nodiscard]] std::function<std::string(std::string_view)> make_summarizer(sink_session const& session);

} // namespace dana::ai
