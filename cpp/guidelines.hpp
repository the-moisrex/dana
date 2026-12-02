#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dana::cpp_core {

    // One ATX heading and its subtree. `begin..end` and `first_line..last_line`
    // are inclusive subtree ranges; `body..direct_end` is the content between
    // this heading and the next one (children are not duplicated in the body).
    struct [[nodiscard]] section {
        std::size_t depth      = 0;
        std::size_t parent     = 0; // 1-based row index, 0 = document root
        std::size_t first_line = 0;
        std::size_t last_line  = 0;
        std::size_t begin      = 0;
        std::size_t body       = 0;
        std::size_t direct_end = 0;
        std::size_t end        = 0;

        std::string slug;
        std::string key;
        std::string anchor;
        std::string title;

        // Lookup aliases beyond `slug`: the rule-key slug, the anchor, the
        // title-derived slug and a short title slug without a trailing
        // parenthetical. Computed after parsing, never serialized.
        std::vector<std::string> aliases;
    };

    struct [[nodiscard]] index {
        std::uint64_t        digest = 0;
        std::vector<section> rows;
    };

    struct [[nodiscard]] stamp {
        std::uintmax_t bytes = 0;
        std::int64_t   ticks = 0;

        bool operator==(stamp const&) const = default;
    };

    [[nodiscard]] stamp file_stamp(std::filesystem::path const& path);

    // Parse the upstream document's ATX-heading conventions. Throws
    // std::runtime_error when the document has no headings or is not UTF-8.
    [[nodiscard]] index parse(std::string_view document);

    // Load the cache when it matches the source and (unless `rebuild`) return it;
    // otherwise parse, save best-effort, and return the fresh index. `verify`
    // re-hashes the source even when size/mtime look unchanged.
    [[nodiscard]] index load_or_build(
      std::filesystem::path const& source_path,
      std::string_view             document,
      std::filesystem::path const& cache_path,
      bool                         rebuild,
      bool                         verify);

    // Resolve a slug, rule key, anchor, title, or a prefix of one. Returns rows in
    // source order. An empty query returns nothing.
    [[nodiscard]] std::vector<section const*> resolve(index const& idx, std::string_view query);

    // Case-insensitive AND search over title and direct body. Results are ranked
    // by title hits, then body hits, then source order, capped at `limit`.
    [[nodiscard]] std::vector<section const*>
    search(index const& idx, std::string_view document, std::span<std::string_view const> terms, std::size_t limit);

    // The raw Markdown for a section: the whole subtree, or only the direct body.
    [[nodiscard]] std::string render_section(std::string_view document, section const& row, bool body_only);

    // Lowercase ASCII and collapse every run of non-alphanumeric characters to a
    // hyphen. Used for slugs and forgiving query matching.
    [[nodiscard]] std::string slugify(std::string_view text);

} // namespace dana::cpp_core
