#pragma once

// Shell-completion support for the native prompts. The fish completions call
//
//     prompt <name> --complete <prefix> [args typed before <prefix>...]
//
// which the dispatcher answers without running the prompt (see main.cpp).
// Every prompt gets its flag completions from its own help text; a prompt adds
// positional or value completions by registering a `complete_fn` (see
// tool_registry.hpp) — the logic lives next to the prompt's argument parser,
// not in the shell script.
//
// Output is one candidate per line, `value<TAB>description` (the description
// is optional), the format `tse.resolve --complete` uses and fish reads.

#include "../core/strings.hpp"

#include <filesystem>
#include <ostream>
#include <span>
#include <string>
#include <string_view>

namespace dana {

    struct [[nodiscard]] completion_request {
        // The token being completed (may be empty).
        std::string_view prefix;
        // The prompt's arguments typed before the current token, in order.
        text::string_views prior_args;
        // The repository root the completion runs in (empty outside a repository).
        // A callback that needs project files uses this instead of rediscovering it.
        std::filesystem::path git_root;
    };

    using completion_fn = void (*)(completion_request const&, std::ostream&);

    namespace completion {

        struct item {
            std::string_view value;
            std::string_view description;
        };

        inline bool matches(std::string_view prefix, std::string_view value) {
            return prefix.empty() || value.starts_with(prefix);
        }

        inline void write_item(std::ostream& os, std::string_view value, std::string_view description = {}) {
            os << value;
            if (!description.empty()) {
                os << '\t' << description;
            }
            os << '\n';
        }

        inline void write_items(std::ostream& os, std::string_view const prefix, std::span<item const> const items) {
            for (auto const& it : items) {
                if (matches(prefix, it.value)) {
                    write_item(os, it.value, it.description);
                }
            }
        }

        inline void write_values(std::ostream& os, std::string_view const prefix, text::string_views values) {
            for (auto const value : values) {
                if (matches(prefix, value)) {
                    write_item(os, value, {});
                }
            }
        }

        // Emits `values` only when the previous argument is `flag`, so a prompt can
        // complete `--format <TAB>`'s value without a state machine.
        inline bool write_values_after_flag(
          std::ostream&             os,
          completion_request const& req,
          std::string_view          flag,
          text::string_views        values) {
            if (req.prior_args.empty() || req.prior_args.back() != flag) {
                return false;
            }
            write_values(os, req.prefix, values);
            return true;
        }

        // Completes the value of `--only`/`--exclude`/`--file` with the repository's
        // changed paths (defined in completion.cpp, where the git helper lives).
        void write_changed_file_values(completion_request const& req, std::ostream& os);

        // Flag completion derived from the prompt's own `render_help_fn` output: the
        // dash- or plus-leading options in the `Options:` block. This covers every
        // prompt without per-file code; a `complete_fn` adds the positional/value
        // candidates.
        inline void write_help_flags(std::ostream& os, std::string_view prefix, std::string_view help) {
            // An empty prefix is the "what can I type here?" position, so it lists
            // every flag; any other non-flag prefix is a positional operand.
            if (!prefix.empty() && prefix.front() != '-' && prefix.front() != '+') {
                return;
            }
            auto const options = help.find("Options:");
            if (options == std::string_view::npos) {
                return;
            }
            std::string_view const body = help.substr(options);

            std::size_t pos = 0;
            while (pos < body.size()) {
                auto const       eol  = body.find('\n', pos);
                std::string_view line = eol == std::string_view::npos ? body.substr(pos) : body.substr(pos, eol - pos);
                pos                   = eol == std::string_view::npos ? body.size() : eol + 1;

                std::size_t i = 0;
                while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) {
                    ++i;
                }
                line.remove_prefix(i);
                if (line.empty() || (line.front() != '-' && line.front() != '+')) {
                    continue;
                }

                // The flag column can hold several comma-separated spellings separated
                // by spaces (`-h, --help`, `--type, -t`); emit them until the
                // description starts (the first word that is not dash-led).
                std::size_t pos2 = 0;
                while (pos2 < line.size()) {
                    while (pos2 < line.size() && (line[pos2] == ' ' || line[pos2] == '\t')) {
                        ++pos2;
                    }
                    if (pos2 >= line.size()) {
                        break;
                    }
                    auto const       end2 = line.find_first_of(" \t", pos2);
                    std::string_view word =
                      line.substr(pos2, end2 == std::string_view::npos ? std::string_view::npos : end2 - pos2);
                    pos2 = end2 == std::string_view::npos ? line.size() : end2;
                    if (!word.empty() && word.back() == ',') {
                        word.remove_suffix(1);
                    }
                    if (word.size() < 2 || (word.front() != '-' && word.front() != '+')) {
                        break;
                    }
                    if (matches(prefix, word)) {
                        write_item(os, word, {});
                    }
                }
            }
        }

    } // namespace completion

    // A name to offer in the line mode: a prompt or a function visible at this
    // point in the chain, with the description shown beside it.
    // todo: this looks like a hack? What's going on?
    struct [[nodiscard]] name_candidate {
        std::string name;
        std::string description;
    };

    // A prompt's candidates: the flags derived from its own help plus its optional
    // complete_fn. Shared by `prompt <name> --complete …` and the whole-line mode
    // below, so both answer from exactly the same place. A file prompt
    // (`file_effect::embeds`) also gets fuzzy file candidates at a positional argument.
    struct tool_descriptor; // tool_registry.hpp — forward-declared so the two
                            // headers never include each other
    void write_prompt_candidates(
      tool_descriptor const&       desc,
      std::string_view             prefix,
      text::string_views           prior_args,
      std::ostream&                out,
      std::filesystem::path const& git_root = {});

    // Fuzzy file and directory candidates for a positional FILE argument. The value
    // is the full path relative to the current directory (so selecting it inserts
    // the whole path), ranked so a basename match comes before a path match. An
    // empty or flag-like prefix yields nothing: the shell's own path completion
    // owns those positions. A file or directory named earlier in `prior_args` is
    // omitted, so `.files a.cpp b<TAB>` does not offer `a.cpp` again.
    void write_file_candidates(
      std::ostream&                out,
      std::string_view             prefix,
      std::filesystem::path const& git_root,
      text::string_views           prior_args = {});

    // Like `write_file_candidates`, but only the repository's changed paths (staged,
    // unstaged, untracked). Used by `.verify` and `.commit`.
    void write_changed_file_candidates(
      std::ostream&                out,
      std::string_view             prefix,
      std::filesystem::path const& git_root,
      text::string_views           prior_args = {});

    // Every registered prompt plus the extra `candidates` (the functions visible at
    // this point in the chain), merged into the catalog's locale-aware order, each
    // in the three spellings the chain accepts (`name`, `.name`, `-name`), filtered
    // by `prefix` and described by its own summary or signature.
    void write_step_names(std::ostream& out, std::string_view prefix, std::span<name_candidate const> candidates = {});

    // Every registered prompt, in the catalog's locale-aware order, in all three
    // spellings the chain accepts (`name`, `.name`, `-name`), each described by its
    // help summary.
    void write_prompt_names(std::ostream& out, std::string_view prefix);

} // namespace dana
