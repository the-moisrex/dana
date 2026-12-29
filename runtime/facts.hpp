#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dana {
    // The keys the dispatcher and the built-in prompts agree on. A key is a plain
    // string, so a prompt family can publish its own without touching the SDK; the
    // constants below exist only to keep the names spelled once.
    enum struct [[nodiscard]] fact_keys : std::uint8_t {
        // The basename stem a later `.save` should derive its filename from.
        save_stem,

        // The response shape the AI was asked for, as a plan: newline-separated
        // `[name=]selector` entries (`command:prompt`, `save.stem=field:filename`).
        // Published by `.expect` and `.delegate`, read by `.extract` (all entries) and
        // by `.each`/`.exec` (the unnamed primary entry only) when they are given no
        // selector of their own. See `sdk/agent.hpp`'s `parse_expect_plan`.
        expect,

        // Declared by `.save` (when it has no explicit target) so `.delegate` knows to
        // ask the AI for a file name and publish the `save.stem` binding for it. The
        // value is a marker ("1"); presence is what matters.
        save_wants_name,

        // What the chain is saving, so `.save` can pick a destination other than the
        // current directory. `.skill.gen` publishes `skill`, which makes a nameless
        // `.save` write `$XDG_DATA_HOME/agents/skills/<stem>/SKILL.md` (the layout the
        // `skill` prompt loads). The value is a short kind name; empty means a plain
        // file in the working directory.
        save_kind,

        // The resolved TSE instrument, published once per chain by whichever `tse*`
        // prompt resolved it first.
        tse_symbol,

        // The provider an AI sink just talked to (`gap`, `dseek`, …), so a later
        // `.ai.reply` in the same chain continues that chat without consulting the
        // on-disk terminal marker. `debate` when the sink was `.ai.debate`.
        ai_provider,

        // The plain answer the previous AI sink produced in this chain. `.ai.reply`
        // drops it from the context it sends: the continued chat already contains it,
        // so only the newly appended instruction should be re-sent.
        ai_answer,

        // The chain's intent, published as an artifact by `.fix`/`.debug`/`.run` (and
        // overridable with `.compress --for`). Read by `.compress` so the same input
        // compresses differently when it is being repaired rather than merely read.
        // Values are `general`, `fix`, `debug`, `review` (`dana::signals::intent`).
        mode,

        // What the chain is *about*: newline-separated focal items — failed Google Test
        // cases, `path:line` error sites, or the files under repair. `.compress` never
        // compresses a focal region and its `gtest.units` compressor keeps the focal
        // test bodies while sampling the rest.
        focus,

        // The files whose content this chain has already emitted, as newline-separated
        // canonical absolute paths. A file prompt reads it through `sdk/file_scope.hpp`,
        // skips what is already there and publishes the union, so a chain like
        // `.read.grep X .files.grep X .files X .read X` embeds each file once.
        files,

        // The symbols a symbol prompt (`.symbol`) expanded, as newline-separated
        // names. A `.symbol` step with only modifiers (`.symbol +deps`) reuses this list
        // instead of failing with a usage error, so it continues the previous
        // symbol step. `.symbol` publishes the names it expanded, so the nearest
        // successful symbol step wins.
        symbol_names,

        // The files a symbol prompt (`.symbol`) emitted, as newline-separated
        // repository-relative paths. Unlike `files`, this is a scope hint rather
        // than a dedup record: `.verify` narrows its change context to it (plus
        // `files`) unless `+all` is given. `.symbol` publishes the union with any
        // prior value, so several `.symbol` steps accumulate.
        symbol_files,

        // The source ranges a symbol prompt (`.symbol`) emitted, one per line as
        // `path<TAB>start<TAB>end` (1-based, inclusive). `.verify` uses these to
        // keep only the diff hunks that touch the emitted symbols; `+file` and
        // `+all` bypass the range filter. `.symbol` publishes the union with any
        // prior value.
        symbol_ranges,

        // Set by a change prompt (`.git-dirty`, `.verify`) that found nothing to
        // report. The value is a marker ("1"); presence tells an AI sink that the
        // chain has no change context to send, so it refuses instead of spending a
        // turn on an empty or selector-only prompt.
        no_changes,

        // The chain-wide file selection filter: newline-separated exclusion patterns
        // (paths, basenames, globs, directories) published by `.files.exclude`, the
        // inclusion groups published by `.files.only` (blank-line separated groups of
        // newline-separated patterns; every group must match), and the absolute search
        // root published by `.files.scope`. Every file prompt reads them through
        // `sdk/file_filter.hpp`.
        excluded_files,
        included_files,
        file_root,

        // The path-alias mapping `.paths.hide` publishes for the rest of the chain: a
        // length-prefixed list of (real root, placeholder) pairs (`sdk/alias.hpp`'s
        // `encode`/`decode`). Every `.ai.*` sink reads it to hide the context it sends
        // and reveal the answer it gets back.
        path_alias,

        // The detected project shape, published by `.project` and re-derived on demand
        // by `.compress` through `dana::project::detect`. `build_dir` is a path, the
        // rest are `dana::project` enum names.
        project_language,
        project_build,
        project_build_dir,
        project_package,
        project_tests,

        // Catalog shaping, newline-separated tool names. A session publishes
        // `tool_extra` to force a tool into the advertised catalog (e.g.
        // `.clang-tidy` adds `clang-tidy`/`nolint`) and `tool_exclude` to drop
        // one. They change the catalog only; they never authorize or deny a
        // direct call, which still goes through policy.
        tool_extra,
        tool_exclude,

        // Set by `.clang-tidy` once it has produced diagnostics, so `.ai.loop` knows
        // the chain is a clang-tidy session: it advertises the `clang-tidy`/`nolint`
        // tools and re-checks edited files automatically. The value is a marker
        // ("1"); `clang_tidy_baseline` holds the verbatim diagnostics that were
        // reported, so a later re-check can send back only what changed.
        clang_tidy,
        clang_tidy_baseline,

        // `.commit +apply`: the staging mode `commit.cpp`'s post-chain finalizer
        // uses once the chain has produced a message. Values are `index` (commit
        // the existing index unchanged), `tracked` (stage tracked
        // modifications/deletions first) or `all` (also stage untracked files).
        // `commit_paths` is the newline-separated set the diff covered, so only
        // those files are staged.
        commit_apply,
        commit_paths,

        // The agent that produced the last agentic answer in this chain
        // (`plain`, `plan`, `build`, …). The history recorder copies it into
        // `turn.agent` so a stored turn names its controller.
        agent,
    };

    [[nodiscard]] std::string_view to_string(fact_keys key) noexcept;

    // True when a newline-separated fact list names `value`. Used by the catalog
    // facts (`tool_extra` / `tool_exclude`) and by a tool's availability hook.
    [[nodiscard]] bool list_contains(std::optional<std::string_view> list, std::string_view value);

    // The only inter-prompt channel. Ordered key/value pairs of strings; a value
    // may contain anything (the wire writes it length-prefixed).
    //
    // Two merge rules, both one line:
    //   * declarations (cheap, argv/env-derived, published before a batch runs)
    //     keep the FIRST writer — order-independent;
    //   * artifacts (published by a finished segment) keep the LAST writer — the
    //     nearest successful segment, which is exactly what `.save` means.
    struct [[nodiscard]] facts {
        struct [[nodiscard]] entry {
            fact_keys   key;
            std::string value;
        };

        void set(fact_keys key, std::string_view value);
        void set(std::string_view key, std::string_view value);

        [[nodiscard]] std::optional<std::string_view> get(fact_keys key) const noexcept;
        [[nodiscard]] std::optional<std::string_view> get(std::string_view key) const noexcept;

        // Drop a key (used when a child prompt must not inherit a chain-wide
        // record, e.g. the file dedup scope of an in-process tool call).
        void erase(fact_keys key);
        void erase(std::string_view key);

        [[nodiscard]] bool empty() const {
            return m_entries.empty();
        }

        [[nodiscard]] std::size_t size() const {
            return m_entries.size();
        }

        // The ordered pairs, for a serializer (the stash store) and for `--facts`
        // displays. The vector is the store's own order: insertion order with a
        // re-set key staying in place.
        [[nodiscard]] std::vector<entry> const& entries() const {
            return m_entries;
        }

        void clear() {
            m_entries.clear();
        }

        // Merge `other` in. overwrite=false keeps an existing value (declarations,
        // first writer wins); overwrite=true replaces it (artifacts, last wins).
        void merge(facts const& other, bool overwrite);

        // Wire codec: count, then length-prefixed key/value pairs. Values may
        // contain anything, including NUL, so the list encoding survives a fork.
        [[nodiscard]] std::string encode() const;
        static facts              decode(std::string_view blob);

      private:
        std::vector<entry> m_entries;
    };

} // namespace dana
