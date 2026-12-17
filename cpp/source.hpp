#pragma once

#include "../runtime/stage.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace dana::cpp_core {

    // The Markdown file the index is built from, plus its contents. The path is
    // the local file (cache or an explicit override), never the URL.
    struct [[nodiscard]] source_file {
        std::filesystem::path path;
        std::string           text;
    };

    // Where downloaded/cached data lives: $PROMPT_CPP_CACHE_DIR, else
    // $XDG_CACHE_HOME/prompt/cpp, else ~/.cache/prompt/cpp, else a temp dir.
    // todo: make this a general function and put it in `core/fs` and not here.
    [[nodiscard]] std::filesystem::path cache_dir(environment const& env);

    // The index cache file for one source. The name is derived from the source's
    // absolute path so an override and the downloaded copy never share a cache.
    [[nodiscard]] std::filesystem::path index_cache_path(std::filesystem::path const& source, environment const& env);

    // Locate the Guidelines Markdown without touching the network. Search order:
    // $PROMPT_CPP_GUIDELINES, <git_root>/cpp/Guidelines.md,
    // <working_dir>/cpp/Guidelines.md, then the cache. Returns nullopt when none
    // exists; completion uses this so a missing cache never starts a download.
    // todo: put every core guideline stuff into their own files, and not put it here.
    [[nodiscard]] std::optional<source_file> try_load_guidelines(environment const& env);

    // Locate the Markdown, downloading it into the cache when it is missing (or
    // when `refresh` is set). Throws soft_error with an actionable message when
    // the file cannot be read or downloaded.
    // todo: make this in its own core guidline file and not in this file.
    [[nodiscard]] source_file load_guidelines(environment const& env, bool refresh);

    // True when `path` has a C++ source or header extension.
    // todo: make a general version out of this, also we have duplicate version of this. The general version should support most languages and not C++ only.
    [[nodiscard]] bool is_source_file(std::string_view path) noexcept;

} // namespace dana::cpp_core
