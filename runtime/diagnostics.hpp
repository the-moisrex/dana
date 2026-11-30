#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace dana::diagnostics {

    // One clang-tidy diagnostic: the `path:line:col: severity: message [check]`
    // header plus everything that follows it up to the next header (the source
    // echo, the caret line, any `note:` blocks). `text` keeps those bytes verbatim
    // so a filtered view can be reassembled without re-rendering.
    struct [[nodiscard]] diagnostic {
        std::string path;
        std::size_t line = 0;
        std::size_t col  = 0;
        std::string severity; // "warning", "error", "note"
        std::string message;  // the message, without the trailing ` [check]`
        std::string check;    // the `[check-name]` suffix, or empty
        std::string text;     // the exact original block, newline-terminated
    };

    // clang-tidy's merged stdout, split into diagnostics and the lines that belong
    // to none of them (the `N warnings generated.` / `Suppressed ...` summary).
    struct [[nodiscard]] parsed_output {
        std::vector<diagnostic>  diagnostics;
        std::vector<std::string> other;
    };

    // Split clang-tidy output into its diagnostics. A header is any line carrying
    // `: warning: `, `: error: ` or `: note: `; the indented lines after it attach
    // to that diagnostic. A blank line or a non-indented line ends the block.
    parsed_output parse(std::string_view output);

    // True when `path` names one of `targets`. The comparison is lexical: equal
    // paths match, and so does a path whose trailing components are the target's
    // (`/repo/ai/x.cpp` vs `ai/x.cpp`). Included-header paths therefore do not
    // match a `.cpp` target, which is what keeps the noise out of the prompt.
    bool matches_targets(std::string_view path, std::vector<std::string> const& targets);

    // The diagnostics whose path names a target, in input order.
    std::vector<diagnostic> filter_to_targets(std::vector<diagnostic> const&  all,
                                              std::vector<std::string> const& targets);

    // The concatenated verbatim text of `diagnostics` (their `text` fields).
    std::string to_text(std::vector<diagnostic> const& diagnostics);

    // A compact `path (N diagnostics)` header per file plus an indented
    // `  check xN` list, most frequent first. Empty when there are no diagnostics.
    std::string summarize(std::vector<diagnostic> const& diagnostics);

    // A numbered `line:col  check` worklist grouped by file, ready to drive
    // line-mode edits.
    std::string to_worklist(std::vector<diagnostic> const& diagnostics);

    // Ready-to-paste `// NOLINTBEGIN(...)` / `// NOLINTEND(...)` and per-line
    // `// NOLINT(check)` placements per file.
    std::string to_suppressions(std::vector<diagnostic> const& diagnostics);

    // What changed between two diagnostic sets. Matching is by (path, check,
    // message) with multiplicity, so a diagnostic that only moved to a new line is
    // not a change; one that appeared or disappeared is. Notes are ignored.
    struct [[nodiscard]] change_set {
        std::vector<diagnostic> added;
        std::vector<diagnostic> removed;
    };

    change_set diff(std::vector<diagnostic> const& before, std::vector<diagnostic> const& after);

    // A compact report of a `change_set`, for the agent loop's automatic re-check:
    // removed diagnostics are listed by location, added ones keep their full text.
    std::string format_change(change_set const& change);

} // namespace dana::diagnostics
