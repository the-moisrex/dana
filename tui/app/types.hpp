#ifndef DANA_TUI_APP_TYPES_HPP
#define DANA_TUI_APP_TYPES_HPP

#include <string>
#include <vector>

namespace dana::tui {

    struct [[nodiscard]] app_options {
        std::string              provider = "openai";
        std::string              model;
        std::string              cwd;
        std::string              agent = "build";
        std::string              theme;
        std::vector<std::string> provider_args;
        bool                     yes = false;
    };

    // todo: this is almost pretty much `session_summary`.
    struct [[nodiscard]] session_entry {
        std::string id; // todo: does this need to be a string?
        std::string cwd;
        std::string model;
        std::string provider;
        std::string agent;
        std::string title;
        double      updated = 0;
    };

    // A snapshot of the working directory's git state for the status bar.
    // Refreshed off the render path (throttled) so libgit2 never blocks a frame.
    struct [[nodiscard]] git_status {
        bool        repo = false;
        std::string branch;
        std::string changes;
        std::string subject;
    };

} // namespace dana::tui

#endif // DANA_TUI_APP_TYPES_HPP
