#pragma once

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana {

    // How to render an embedded file: `head_lines` caps the kept lines (--head) and
    // `numbered` prefixes each kept line with its line number (--num/--numbered).
    struct [[nodiscard]] file_options {
        std::optional<std::size_t> head_lines;
        bool                       numbered = false;
        // False when `--no-dedup` asks this prompt to embed a file even though an
        // earlier segment already emitted it (a continuation read, for example).
        bool dedup                          = true;
    };

    [[nodiscard]] std::string_view infer_lang(std::string_view name) noexcept;

    // Path overload. Note: filename().string() may allocate; prefer the string_view overload in hot loops.
    [[nodiscard]] std::string_view infer_lang(std::filesystem::path const& file);


    // The content truncated to the first N lines (each keeping its newline) when a
    // --head cap is present, or unchanged when it is absent. A cap of 0 keeps a
    // single line — `sed` treats a range whose end precedes its start as just the
    // first line.
    std::string trim_context(std::string_view content, std::optional<std::size_t> head_lines);

    // Like trim_context but for content that still carries its trailing newline
    // (read straight from a file): the trailing newlines are dropped first and
    // exactly one is added back. A --head cap of 0 keeps a single line, matching
    // sed's `1,0p`.
    std::string trim_context_nl(std::string_view content, std::optional<std::size_t> head_lines);

    // Port of `printf '%s' "$text" | head -n N` captured through `$(...)`: the
    // first N lines of text (N = 0 prints none), returned with no trailing
    // newline. This is the shape run/clang-tidy use for their --head truncation
    // (unlike trim_context, `head -n 0` really prints nothing).
    std::string head_output(std::string_view text, std::size_t n);

    std::string read_file(std::filesystem::path const& path);

    // Append `line_number: line\n` to `output`. Shared by `.read` and `.symbol` so
    // both use exactly the same numbered-line shape.
    void append_numbered_line(std::string& output, std::size_t line_number, std::string_view line);

    // Prefix every line of `text` with a right-aligned line number and " | " when
    // `numbered`; returns `text` unchanged otherwise. The numbers are relative to
    // `text` (so a --head-trimmed file numbers 1..N) and the input's trailing
    // newline, if any, is preserved exactly once.
    std::string number_lines(std::string_view text, bool numbered);

    // Extra metadata for a <file ...> open tag. In API mode the inner header is
    // omitted and these attributes carry its details (lines, status, line, ...).
    using file_attribute  = std::pair<std::string, std::string>;
    using file_attributes = std::vector<file_attribute>;

    // The body of a fenced file block: ```lang\n<content>\n```\n. The closing
    // fence is indented by `fence_indent` when given (the CMake prompt uses it).
    // With `blank_line_before_close` the existing extra blank line before the
    // closing fence is preserved.
    std::string fenced_file_body(
      std::string_view lang,
      std::string_view content,
      bool             blank_line_before_close = false,
      std::string_view fence_indent            = {});

    // Render a file block with explicit <file ...>...</file> delimiters. `header`
    // is the Chat-mode inner heading (including its separating newlines); API
    // mode omits it and emits `attributes` on the open tag instead. `body` is the
    // rendered content (fence and/or numbered lines). Trailing newlines in the
    // body are normalized so the closing tag sits on its own line.
    std::string render_file_block(
      std::string_view       name,
      std::string_view       header,
      std::string_view       body,
      file_attributes const& attributes = {},
      bool                   api_mode   = false);

    // Append the same block as render_file_block(name, header,
    // fenced_file_body(lang, number_lines(trim_context(content, opts.head_lines),
    // opts.numbered), blank_line_before_close), attributes, api_mode) directly to
    // `out`, avoiding the intermediate full-size strings.
    void append_file_block(
      std::string&           out,
      std::string_view       name,
      std::string_view       header,
      std::string_view       lang,
      std::string_view       content,
      file_options           opts,
      file_attributes const& attributes,
      bool                   api_mode,
      bool                   blank_line_before_close = false);

    // The same delimiter for a directory listing (<directory ...>).
    std::string render_directory_block(
      std::string_view       name,
      std::string_view       header,
      std::string_view       body,
      file_attributes const& attributes = {},
      bool                   api_mode   = false);

    // Compatibility wrappers for callers that only need the bare delimiter.
    std::string wrap_file_block(std::string_view name, std::string_view body);
    std::string wrap_directory_block(std::string_view name, std::string_view body);

    std::string embed_file(
      std::filesystem::path const& path,
      std::string_view             label    = {},
      file_options                 opts     = {},
      bool                         api_mode = false);

    // The file-embedding shape every file-prompt uses: a "File: <name>" header, the
    // content in a language-tagged fence, capped by --head, and a trailing blank
    // line, wrapped in <file name="...">...</file>. In API mode the inner header is
    // omitted. Unlike embed_file this keeps the exact inner byte layout of the
    // open-coded `output += ...` sequence, so prompts can be simplified without
    // changing the output layout.
    std::string embed_file_block(std::filesystem::path const& file, file_options opts, bool api_mode = false);

    // The warning every file prompt prints to stderr when a FILE argument does not
    // resolve to a readable regular file (10 identical sites).
    void warn_missing_file(std::string& errors, std::string_view name);

    // Append `warn_missing_file` for every unresolved FILE argument.
    void warn_missing_files(std::string& errors, std::vector<std::string_view> const& names);

    // The stdin content with trailing newlines dropped, followed by a blank line.
    // head_lines is ignored (only trim_context applies it), so it is ignored here.
    std::string embed_stdin(std::string_view content, std::optional<std::size_t> head_lines);

} // namespace dana
