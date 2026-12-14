#pragma once

// Model-aware context compaction (Phase 7).
//
// The transcript and the chat tool blocks are the two places Dana controls that
// grow without bound. This module turns a token budget into a smaller
// transcript without ever orphaning a tool result:
//
//   API: keep whole units from the end. A unit is a user message, a plain
//        assistant message, or an assistant `tool_calls` message plus all of
//        its `tool` results. Units are never split.
//   Chat: keep the trailing `### Tool:` blocks that fit and replace older ones
//        with one summary block. Non-tool prose is never touched.
//
// The estimator is deliberately conservative (see `estimate_tokens`); callers
// keep a safety margin on top. `max_content_bytes` / `max_history` are not
// token budgets and are not consulted here.

#include <cstddef>
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace dana::ai::compaction {

    // todo: move token functions into their own file.
    // Conservative token estimate: one token per three bytes (rounded up) plus
    // one token for a non-empty string. English prose and source code usually
    // fit in ~4 bytes/token, so this over-estimates; CJK can exceed it, which is
    // why callers keep a safety margin. It is an estimate, not a tokenizer.
    [[nodiscard]] std::size_t estimate_tokens(std::string_view text) noexcept;

    // The token cost of one structured message (role, content, tool calls and
    // ids), including a small per-message overhead.
    [[nodiscard]] std::size_t estimate_message_tokens(nlohmann::json const& message) noexcept;

    // A context budget. `context_tokens == 0` disables compaction.
    struct [[nodiscard]] budget {
        std::size_t context_tokens      = 0;
        std::size_t reserved_completion = 4096;
        std::size_t safety_margin       = 1024;
        // Tokens the request spends outside the compacted material: the system
        // prompt, the tool definitions, and any fixed preamble.
        std::size_t fixed_tokens        = 0;
    };

    // True when the budget asks for compaction (`context_tokens` is non-zero).
    [[nodiscard]] bool enabled(budget const& obj) noexcept;

    // Tokens left for the transcript / tool blocks. Never negative.
    [[nodiscard]] std::size_t available(budget const&) noexcept;

    // todo: the name `options` is too general
    struct [[nodiscard]] options {
        // Focal paths (`path` or `path:line`). A tool result that mentions one
        // is kept even when it is old, and a fenced region for one is never
        // compressed.
        std::vector<std::string> focus;
        // Run the compress/ engine over fenced code in kept tool results.
        bool compress = true;
        // Optional LLM summarizer. When the transcript is over budget, the
        // oldest units that would be dropped are handed to this callback and
        // replaced by its summary. An empty result (or an exception) falls back
        // to the deterministic drop-with-marker path.
        std::function<std::string(std::string_view)> summarize;
    };

    // todo: message report and text report sound and look the same, should we merge it?
    struct [[nodiscard]] message_report {
        nlohmann::json messages;
        std::size_t    before            = 0;
        std::size_t    after             = 0;
        std::size_t    dropped_messages  = 0;
        std::size_t    compacted_results = 0;
        bool           changed           = false;
    };

    struct [[nodiscard]] text_report {
        std::string text;
        std::size_t before            = 0;
        std::size_t after             = 0;
        std::size_t dropped_blocks    = 0;
        std::size_t compressed_blocks = 0;
        bool        changed           = false;
    };

    // API mode. Leading system/developer messages are always kept. When the
    // transcript exceeds `limits.available()`, whole units are dropped from the
    // front (a summary message records how many); focal units are retained.
    // When `opt.summarize` is set, the dropped units are summarized by the LLM
    // instead of only being counted. Kept tool results are compressed and, as a
    // last resort, truncated with an explicit note. The last unit is always kept
    // so the request has a prompt.
    [[nodiscard]] message_report
    compact_messages(nlohmann::json const& messages, budget const& limits, options const& opt = {});

    // Chat mode. Only `### Tool:` blocks are candidates; everything else in
    // `text` is copied verbatim. Older blocks are replaced by one summary block
    // when the text exceeds the budget. When `opt.summarize` is set, that block
    // is the LLM's summary of the dropped results.
    [[nodiscard]] text_report compact_text(std::string_view text, budget const& limits, options const& opt = {});

    // Compress fenced code regions in `text` with the compress/ engine. Focal
    // paths pass through unchanged. Returns `text` unchanged when nothing was
    // compressed.
    [[nodiscard]] std::string compress_fenced(std::string_view text, options const& opt);

    // The window used when the provider does not report one. API endpoints get
    // a larger default than browser chats; both are conservative.
    [[nodiscard]] std::size_t default_context_tokens(bool native_api) noexcept;

} // namespace dana::ai::compaction
