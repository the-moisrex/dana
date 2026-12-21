#pragma once

#include "strings.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <git2.h>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dana::git {

    // Annotate ordinary unified diffs using destination-file line numbers.
    // Combined diffs (multiple prefix columns) are left unchanged.
    std::string add_line_numbers_to_diff(std::string_view diff);

    // Keep/drop whole-file blocks of a unified diff with a caller predicate on the
    // repository-relative path (the destination path, or the old path for a deletion).
    // Text before the first `diff ` line is preserved unchanged.
    std::string filter_diff(std::string_view diff, std::function<bool(std::string_view)> const& keep);

    // Keep/drop whole-file blocks of a unified diff.
    //   * `includes` non-empty => only blocks whose path matches one of them are kept.
    //   * `excludes`          => blocks whose path matches any of them are dropped.
    // Paths are matched both verbatim and by basename, using `detail::glob_match`.
    // A wildcard-free pattern also names a directory (its whole subtree is matched)
    // and, when it has no `/`, a directory component anywhere in the path.
    std::string filter_diff_by_path(std::string_view diff, text::string_views includes, text::string_views excludes);

    // The repository-relative paths a unified diff touches: both sides of a
    // rename and the old path of a deletion, deduplicated and sorted. Used to
    // stage exactly the files a diff showed.
    std::vector<std::string> diff_paths(std::string_view diff);

    // Thread-safe process-wide runtime manager for libgit2.
    class [[nodiscard]] runtime final {
      public:
        static void ensure_initialized();

        runtime(runtime const&)                = delete;
        runtime& operator=(runtime const&)     = delete;
        runtime(runtime&&) noexcept            = delete;
        runtime& operator=(runtime&&) noexcept = delete;

      private:
        runtime();
        ~runtime();
    };

    // RAII deleter for git_repository handles.
    struct repository_deleter final {
        void operator()(git_repository* repo) const noexcept;
    };

    using repository_ptr = std::unique_ptr<git_repository, repository_deleter>;

    // Extracts the last libgit2 error message safely without throwing.
    [[nodiscard]] std::string_view last_error_message() noexcept;

    // Opens a git repository, searching parent directories from `path`.
    [[nodiscard]] repository_ptr open_repository(
      std::string_view path         = ".",
      unsigned int     flags        = GIT_REPOSITORY_OPEN_CROSS_FS,
      char const*      ceiling_dirs = nullptr);

    // Attempts to open a repository, returning an empty pointer if none exists.
    [[nodiscard]] repository_ptr try_open_repository(
      std::string_view path         = ".",
      unsigned int     flags        = GIT_REPOSITORY_OPEN_CROSS_FS,
      char const*      ceiling_dirs = nullptr) noexcept;

    // High-performance check for whether `path` is inside any git worktree.
    // Does not allocate a repository handle if none is found.
    [[nodiscard]] bool is_inside_worktree(std::string_view path = ".") noexcept;

    // -------------------------------------------------------------------------
    // Repository queries (libgit2; no subprocess)
    // -------------------------------------------------------------------------

    enum struct [[nodiscard]] diff_target : std::uint8_t {
        workdir,  // index -> working tree (git diff)
        cached,   // HEAD -> index (git diff --cached)
        revision, // tree of `revision` -> working tree (git diff REV)
    };

    struct [[nodiscard]] diff_request {
        diff_target              target = diff_target::workdir;
        std::string              revision{};         // revision target: base revision
        std::string              exclude_revision{}; // `--not`: diff exclude_revision..revision
        std::vector<std::string> pathspec{};         // cwd-relative or absolute paths
        bool                     name_only              = false;
        bool                     name_status            = false;
        bool                     include_untracked      = false;
        bool                     show_untracked_content = false;
        // Unified-diff context lines; negative keeps libgit2's default (3).
        // `.verify` uses 0 so symbol-range filtering can drop unrelated hunks
        // without dragging neighbouring changes along.
        int context_lines                               = -1;
    };

    // The current branch name, or "" for a detached/unborn HEAD
    // (`git branch --show-current`).
    std::string current_branch(std::string_view path = ".");

    // `git status --short`.
    std::string status_short(std::string_view path = ".");

    // `git log --oneline -<count>` (newest first, one trailing newline per line).
    std::string log_oneline(std::size_t count, std::string_view path = ".");

    // A unified diff (or a name list) produced by libgit2.
    std::string diff(std::string_view path, diff_request const& request);

    // Repository paths of tracked files (`git ls-files`), sorted. Paths are
    // relative to `path` and limited to its subtree, exactly like running
    // `git ls-files` in that directory. `pathspec` entries are cwd-relative or
    // absolute.
    std::vector<std::string> tracked_files(std::string_view path, std::vector<std::string> const& pathspec = {});

    // Paths of untracked-but-not-ignored files
    // (`git ls-files --others --exclude-standard`), sorted and relative to `path`.
    std::vector<std::string> untracked_files(std::string_view path, std::vector<std::string> const& pathspec = {});

    // Tracked plus untracked-but-not-ignored files, sorted and unique.
    std::vector<std::string> all_files(std::string_view path);

    // Paths with staged, unstaged, or untracked changes (repo-relative to `path`,
    // sorted and unique). Deletions keep the deleted path. Used by completion.
    std::vector<std::string> changed_files(std::string_view path = ".", std::vector<std::string> const& pathspec = {});

    // The absolute worktree root (`git rev-parse --show-toplevel`), or "".
    std::string toplevel(std::string_view path = ".");

    // The upstream tracking branch name (`git rev-parse --abbrev-ref @{u}`), or "".
    std::string upstream_branch(std::string_view path = ".");

    // True when `file` is tracked by the index (`git ls-files --error-unmatch`).
    bool is_tracked(std::string_view path, std::string_view file);

    // `git grep -E -l <patterns> -- <globs>`: true when any tracked file matches
    // one of the extended regular expressions.  Empty `globs` searches every file.
    bool grep(std::string_view path, text::string_views patterns, std::span<char const* const> globs = {});

    // -------------------------------------------------------------------------
    // Index mutations (libgit2; no subprocess)
    // -------------------------------------------------------------------------

    // Stage the given repository-relative paths. Tracked modifications and
    // deletions are always updated; `include_untracked` also adds new files.
    // An empty `paths` is a no-op (never "stage everything").
    void stage(std::string_view path, std::vector<std::string> const& paths, bool include_untracked);

    // Create a commit from the current index with `message`, updating HEAD.
    void commit(std::string_view path, std::string_view message);

} // namespace dana::git
