#pragma once

// Flat user/project configuration (`config.json`). The user file lives at
// `$XDG_CONFIG_HOME/prompt/config.json` (or `~/.config/prompt/config.json`);
// the project file at `<git-root>/.prompt/config.json` overrides it.
//
// Schema:
//   {
//     "title_ai": true | false | "<provider>",   // optional AI title generation
//     "title_model": "<model>",                  // optional model override
//     "cli_description": true | false            // show/request cli descriptions
//   }
//
// `title_ai` absent/false/"" disables AI titles; `true` uses the current
// session provider/model; a non-empty string names the provider (e.g.
// "gap-api" or "chat.gap"). `cli_description` defaults to true; false stops
// the prompt from asking for one-sentence cli descriptions and hides them.

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>

namespace dana {

    struct [[nodiscard]] title_config {
        bool        ai_enabled = false;
        std::string provider; // empty => current session provider
        std::string model;    // empty => current/default model
    };

    struct [[nodiscard]] app_config {
        title_config title;
        bool         cli_description = true;
    };

    // Merge one JSON object into `config` (later calls override earlier ones).
    void apply_config_json(app_config& config, nlohmann::json const& data);

    // Load the user config, then the project config when `git_root` is set.
    [[nodiscard]] app_config load_config(std::filesystem::path const& git_root = {});

} // namespace dana
