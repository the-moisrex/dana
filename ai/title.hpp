#pragma once

// Optional AI-generated session titles. Disabled by default; the caller decides
// when to invoke it (after the first successful turn, unless the user renamed
// the session). The generator opens a throwaway conversation, asks for a short
// title and never throws.

#include <string>
#include <string_view>

namespace dana::ai {

    // Clean a model answer into a single-line title: drop prose/fences, leading
    // "Title:" labels, surrounding quotes and trailing punctuation, then
    // collapse whitespace and truncate.
    [[nodiscard]] std::string parse_title_answer(std::string_view answer);

    // Generate a short title from `context` using `provider_name` (a provider
    // label such as "gap-api", "chat.gap" or "ai.gap"). `model` may be empty to
    // use the provider default. Returns an empty string on any failure.
    [[nodiscard]] std::string
    generate_title(std::string_view provider_name, std::string_view model, std::string_view context);

} // namespace dana::ai
