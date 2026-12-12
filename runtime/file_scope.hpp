#pragma once

#include "facts.hpp"

#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace dana {

    // The canonical key for a file path: the absolute, symlink-resolved form when
    // the filesystem can answer, otherwise the absolute lexically-normal path. Two
    // spellings of the same file (`app/prompt/main.cpp`, `./app/prompt/main.cpp`, an absolute
    // path) therefore collapse to one key.
    [[nodiscard]] std::string file_key(std::filesystem::path const& path);

    // The chain-wide record of files whose content has already been emitted. A file
    // prompt builds one from `prior_of(v)`, skips `seen()` files, `mark()`s the ones it
    // emits, and publishes `fact()` — the union, because artifact merging keeps the
    // last writer and a prompt must not drop what an earlier segment recorded.
    //
    // The dispatcher runs a batch containing an `file_effect::embeds` prompt sequentially,
    // so a later file prompt sees the earlier one's `keys::files` artifact.
    struct [[nodiscard]] file_scope {
        explicit file_scope(facts const& prior);

        [[nodiscard]] bool        seen(std::filesystem::path const& path) const;
        void                      mark(std::filesystem::path const& path);
        [[nodiscard]] std::string fact() const;

        // The ordered canonical keys the scope holds: the chain's already-emitted
        // files plus anything this prompt marked. A prompt that operates on the
        // chain's files without embedding them (`.clang-tidy`) reads this instead
        // of asking for the same FILE arguments again.
        [[nodiscard]] std::vector<std::string> const& files() const;

      private:
        std::vector<std::string>        order_;
        std::unordered_set<std::string> set_;
    };

} // namespace dana
