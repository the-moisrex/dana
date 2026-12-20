#pragma once

#include "access.hpp"
#include "chain_state.hpp"
#include "facts.hpp"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <cstdint>

namespace dana {


    // Process-wide, built once at startup and never written again: where the repo
    // is, where this executable lives, and the clipboard/file-picker services.
    // todo: I hate that we have this environment thing; whoever needs these, can just simply call the functions that get them.
    struct [[nodiscard]] environment {
        std::filesystem::path git_root;
        // The directory the dispatcher was started in, captured once so every
        // segment agrees (and so a prompt never has to call current_path()).
        std::filesystem::path working_dir;
        std::filesystem::path exe_path;
        std::string (*clipboard_content)()                                           = nullptr;
        std::optional<std::string> (*clipboard_identifier)()                         = nullptr;
        std::vector<std::filesystem::path> (*select_files)()                         = nullptr;
        std::optional<std::filesystem::path> (*resolve_input_file)(std::string_view) = nullptr;
    };

    // The live-terminal writers a dispatcher installs on a result. A parallel or
    // captured segment leaves the stream flags false, so write_stdout() only
    // accumulates and the dispatcher emits the result in chain order; a streaming
    // segment tees each chunk as it arrives. `finish_stdout`/`finish_stderr` let
    // the writer flush any framing state (a held trailing newline, a buffered
    // sanitizer tail) once the tool returns.
    struct [[nodiscard]] stream_config {
        std::function<void(std::string_view)> stdout_writer;
        std::function<void(std::string_view)> stderr_writer;
        std::function<void()>                 finish_stdout;
        std::function<void()>                 finish_stderr;
        bool                                  stream_stdout = false;
        bool                                  stream_stderr = false;
    };

    // The shared, spend-once stdin. `piped()` says a pipe was attached;
    // `available()` says nobody has read it yet; `text()` is empty once spent.
    struct [[nodiscard]] stdin_source {
        void load(std::string inp_content);

        [[nodiscard]] bool piped() const noexcept {
            return m_piped;
        }

        [[nodiscard]] bool spent() const noexcept {
            return m_spent;
        }

        [[nodiscard]] bool available() const noexcept {
            return m_piped && !m_spent;
        }

        [[nodiscard]] std::string_view text() const noexcept {
            return m_spent ? std::string_view{} : m_content;
        }

        void set_text(std::string_view const new_text) {
            m_content = new_text;
        }

        void spend() noexcept {
            m_spent = true;
        }

      private:
        std::string m_content;
        bool        m_piped = false;
        bool        m_spent = false;
    };

    // Everything a segment may read. All views point into dispatcher-owned storage
    // that outlives the call; a segment never mutates chain state.
    // todo: must be removed and merged into context
    struct [[nodiscard]] view {
        std::string_view   name;
        text::string_views args;
        // The accumulated chain text before this segment (the sink barrier).
        std::string_view text;
        // The segment's 0-based position in the chain. A prompt that behaves
        // differently as the first content producer (`.verify` errors on no
        // changes only when nothing precedes it) reads this.
        std::size_t index = 0;
        // The verbatim tokens of a body-taking prompt (`.each`), empty otherwise.
        // NOLINTNEXTLINE(readability-redundant-member-init) — keep `view{...}` aggregates warning-free.
        text::string_views body{};
        // Declarations for this batch plus the artifacts of completed segments.
        // Borrowed pointers (not references) keep the struct assignable; the
        // `prior_of`/`env_of`/`in_of` free functions read them.
        facts const*       prior_       = nullptr;
        environment const* env_         = nullptr;
        stdin_source*      in_          = nullptr;
        // The live chain state (sinks only; null for ordinary prompts and in the
        // no-sink path). Read-only: a prompt never mutates it. `.stash` reads the
        // raw text and artifacts from here, without the redaction legend the sink
        // input carries.
        chain_state const* chain        = nullptr;
        // The shared sink `--head` value, when one was given (sinks only). The
        // dispatcher has already applied it to `text`; a sink that reads `chain`
        // applies it itself.
        std::optional<std::size_t> head = std::nullopt;
        // The capability mask this run grants. Direct chains get everything;
        // an agent narrows it through `loop_spec::granted` and nested tools
        // inherit the parent's mask.
        access granted                  = access::all;
        // True when the segment runs as an API tool call. File-producing tools
        // omit their inner "File: ..." / "Read file ..." heading in API mode and
        // carry its details as <file ...> attributes instead. Direct chains and
        // chat transports keep the heading (the default).
        bool api_mode                   = false;
    };

    // Everything a segment may produce. The dispatcher sanitizes `out`, merges
    // `published`, prints `err`/`stderr_buffer`, and applies the flags.
    // todo: must be removed and merged into context
    struct [[nodiscard]] result {
        std::string out;
        std::string err;
        std::string stderr_buffer;
        facts       published;
        bool        no_clipboard = false;
        // Sink-only: drop the accumulated context after this sink succeeds
        // (`.clear`, and `.flush` once its file is written).
        bool clear               = false;
        // Sink-only: replace the whole chain state (text, facts, redaction flag and
        // failure taint) with this snapshot. `.stashed` uses it to continue a saved
        // context. When `restore_append` is set the history merge is recorded as an
        // append (the snapshot already contains the appended text).
        std::optional<chain_state> restore;
        bool                       restore_append = false;
        // Sink-only: keep `out` for the chain context and the history record but do
        // not print or copy it (`.stashed --quiet`).
        bool silent                               = false;
        // Ask the TUI to fold this tool's output by default (long listings,
        // skills, read-only command output).
        bool folded                               = false;
        bool stdout_streamed                      = false;
        bool stderr_streamed                      = false;
        // Installed by the dispatcher (see stream_config): tools write chunks
        // through write_stdout/write_stderr, which always accumulate and tee to
        // the live writer when one is installed.
        stream_config stream{};
        // Per-invocation typed output filter installed by the adapter for
        // legacy `execute_fn` tools. Middleware nodes route through
        // `context::emit`, which applies the same pipeline directly.
        std::function<void(std::uint8_t, std::string&)> output_filter{};

        void write_stdout(std::string_view chunk);
        void write_stderr(std::string_view chunk);
        void finish_streams() const;
    };

    // The cheap, argv/env-derived pre-pass: run in the dispatcher (the parent)
    // before a batch forks, so parallel siblings agree on one identity. A hook must
    // not print, must not touch the network, and must treat `args`/`environment`
    // as its only inputs.
    struct [[nodiscard]] declaration {
        text::string_views args;
        environment const* env_      = nullptr;
        facts const*       prior_    = nullptr;
        facts*             declared_ = nullptr;
        access             granted   = access::all;
    };

    // The post-chain hook: run once after every segment has finished, in argv
    // order (deduplicated by descriptor). It sees the final artifacts and text,
    // so a prompt can act on what a later sink produced (`.commit +apply` commits
    // the AI's answer). It reports failure by throwing `tool_error`, exactly
    // like `preflight`; the dispatcher prints it and sets the exit code.
    struct [[nodiscard]] finalize_view {
        text::string_views args;
        environment const* env_   = nullptr;
        facts const*       known_ = nullptr;
        std::string_view   text;
        bool               incomplete = false;
        access             granted    = access::all;
    };

    // Read the borrowed fields of the aggregate views. Free functions keep the
    // structs plain (no member functions) while still naming the intent.
    [[nodiscard]] inline facts const& prior_of(view const& v) noexcept {
        return *v.prior_;
    }

    [[nodiscard]] inline environment const& env_of(view const& v) noexcept {
        return *v.env_;
    }

    [[nodiscard]] inline stdin_source& in_of(view const& v) noexcept {
        return *v.in_;
    }

    [[nodiscard]] inline environment const& env_of(declaration const& d) noexcept {
        return *d.env_;
    }

    [[nodiscard]] inline facts const& prior_of(declaration const& d) noexcept {
        return *d.prior_;
    }

    [[nodiscard]] inline facts& declared_of(declaration const& d) noexcept {
        return *d.declared_;
    }

    [[nodiscard]] inline environment const& env_of(finalize_view const& f) noexcept {
        return *f.env_;
    }

    [[nodiscard]] inline facts const& known_of(finalize_view const& f) noexcept {
        return *f.known_;
    }

    [[nodiscard]] inline access access_of(view const& v) noexcept {
        return v.granted;
    }

    [[nodiscard]] inline access access_of(declaration const& d) noexcept {
        return d.granted;
    }

    [[nodiscard]] inline access access_of(finalize_view const& f) noexcept {
        return f.granted;
    }

    // The dispatcher-injected services, as free functions taking the environment.
    [[nodiscard]] std::string                          clipboard_content(environment const& env);
    [[nodiscard]] std::optional<std::string>           clipboard_identifier(environment const& env);
    [[nodiscard]] std::vector<std::filesystem::path>   select_files(environment const& env);
    [[nodiscard]] std::optional<std::filesystem::path> resolve_input_file(
      environment const& env,
      std::string_view   wanted);

    // Run another registered prompt in-process with a fresh result. The child sees
    // the parent's environment and facts (plus `extra_facts`); its own stdin is the
    // optional `stdin_text`. `inherit_file_scope` is false for a tool call, which
    // must read a file even when the chain already embedded it (the `keys::files`
    // dedup record is dropped). Errors propagate to the caller as usual.
    result run_sub_tool(
      view const&                     parent,
      std::string_view                name,
      text::string_views              args,
      std::optional<std::string_view> stdin_text         = std::nullopt,
      facts const*                    extra_facts        = nullptr,
      bool                            inherit_file_scope = true);

    // Like `run_sub_tool`, but the child's chain text is `text` instead of
    // empty. A tool that runs a nested prompt (a subagent) needs this because
    // the AI prompts read their task from the chain text, not stdin.
    result run_sub_tool_text(
      view const&                     parent,
      std::string_view                name,
      text::string_views              args,
      std::string_view                text,
      std::optional<std::string_view> stdin_text         = std::nullopt,
      facts const*                    extra_facts        = nullptr,
      bool                            inherit_file_scope = true);

} // namespace dana
