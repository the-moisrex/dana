#pragma once

// The interactive `question` tool's transport contract.
//
// The tool itself is pure data: it validates the model's questions and hands
// them to whichever channel can answer them. The CLI installs the TTY reader
// below; the ACP server installs an editor round-trip; an unattended run leaves
// the callback empty, which makes the tool cancel the turn instead of guessing.
//
// A dismissed question is `nullopt`, not an empty answer: the caller must stop
// the turn rather than pretend the user chose nothing.

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace dana::question {

    struct option {
        std::string label;
        std::string description;
    };

    struct item {
        std::string         question;
        std::string         header;
        std::vector<option> options;
        bool                multiple = false;
    };

    // One entry per asked question, in order. `selected` holds the labels the
    // user picked; `custom` holds free-form text when the channel supports it.
    struct answer {
        std::vector<std::vector<std::string>> selected;
        std::vector<std::string>              custom;
    };

    // Returns the answers, or `nullopt` when the user dismissed the prompt.
    using ask_fn = std::function<std::optional<answer>(std::vector<item> const&)>;

    // The CLI channel: prompt on the controlling terminal. Returns `nullopt`
    // when there is no terminal or the user answers "cancel"/"q".
    std::optional<answer> tty_ask(std::vector<item> const& items);

} // namespace dana::question
