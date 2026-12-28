#pragma once

// Deterministic ("offline") session titles. A title is derived from the user's
// first submission: explicit prose or a `.note` wins, otherwise each tool in
// the chain gets a chance to supply a cheap title hint through its descriptor's
// `title_fn`, then an AI/actor sink name, then the first tool name humanized.

#include "../core/strings.hpp"
#include "facts.hpp"
#include "stage.hpp"

#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    // What a tool's title callback sees. Everything is borrowed and read-only;
    // callbacks must be cheap, side-effect free and non-throwing.
    struct [[nodiscard]] tool_title_context {
        text::string_views args;
        environment const* env   = nullptr;
        facts const*       prior = nullptr;
    };

    // Split composer text into chain tokens: whitespace separated, with
    // single/double quotes and backslash escapes inside double quotes.
    [[nodiscard]] std::vector<std::string> tokenize_chain(std::string_view text);

    // Collapse whitespace and truncate at a word boundary with an ellipsis.
    [[nodiscard]] std::string truncate_title(std::string_view text, std::size_t max = 60);

    // Humanize a tool name: `.git.diff` -> "Git diff", `chat.gap` -> "Chat gap".
    [[nodiscard]] std::string humanize_tool_name(std::string_view name);

    // Helpers for tool title callbacks: the first positional operand (skipping
    // flags, `.tool` tokens and the value of any flag in `value_flags`) and the
    // basename of a path.
    [[nodiscard]] std::string_view first_title_operand(text::string_views                      args,
                                                       std::initializer_list<std::string_view> value_flags = {});
    [[nodiscard]] std::string_view last_title_operand(text::string_views                      args,
                                                      std::initializer_list<std::string_view> value_flags = {});
    [[nodiscard]] std::string      title_basename(std::string_view path);
    // The value of `--flag VALUE` or `--flag=VALUE`, or empty when absent.
    [[nodiscard]] std::string_view title_flag_value(text::string_views args, std::string_view flag);

    // Deterministic title for a user submission. Never returns a trailing
    // newline; returns an empty string when nothing useful can be derived.
    [[nodiscard]] std::string
    offline_title(std::string_view submission, environment const& env = {}, facts const& prior = {});

} // namespace dana
