#pragma once

#include "access.hpp"
#include "chain_state.hpp"
#include "facts.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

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

    // Run another registered prompt in-process with a fresh child context. The
    // child sees the parent's environment and facts (plus `extra_facts`); its own
    // stdin is the optional `stdin_text`. `inherit_file_scope` is false for a tool
    // call, which must read a file even when the chain already embedded it (the
    // `keys::files` dedup record is dropped). Errors propagate to the caller as
    // usual.
    struct basic_context;
    [[nodiscard]] basic_context run_sub_tool(
      basic_context const&            parent,
      std::string_view                name,
      text::string_views              args,
      std::optional<std::string_view> stdin_text         = std::nullopt,
      facts const*                    extra_facts        = nullptr,
      bool                            inherit_file_scope = true);

    // Like `run_sub_tool`, but the child's chain text is `text` instead of
    // empty. A tool that runs a nested prompt (a subagent) needs this because
    // the AI prompts read their task from the chain text, not stdin.
    [[nodiscard]] basic_context run_sub_tool_text(
      basic_context const&            parent,
      std::string_view                name,
      text::string_views              args,
      std::string_view                text,
      std::optional<std::string_view> stdin_text         = std::nullopt,
      facts const*                    extra_facts        = nullptr,
      bool                            inherit_file_scope = true);

} // namespace dana
