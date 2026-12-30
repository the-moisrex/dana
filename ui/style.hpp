#pragma once

// Neutral presentation vocabulary shared by components, the view tree, and
// every backend. No terminal colors or terminal-specific types belong here.

#include <cstdint>
#include <optional>
#include <string>

namespace dana::ui {

    enum struct severity : std::uint8_t {
        info,
        success,
        warning,
        error,
    };

    enum struct align : std::uint8_t {
        left,
        right,
        center,
    };

    enum struct direction : std::uint8_t {
        vertical,
        horizontal,
    };

    // Semantic style roles. A backend maps each role to its own palette.
    enum class role : std::uint8_t {
        base,
        muted,
        accent,
        heading,
        code,
        code_block,
        link,
        quote,
        success,
        warning,
        error,
        info,
        tool,
        thought,
        user,
        assistant,
        border,
        selection,
        syn_keyword,
        syn_type,
        syn_string,
        syn_number,
        syn_comment,
        syn_function,
        syn_operator,
        syn_constant,
        syn_variable,
        syn_property,
        syn_preprocessor,
        syn_tag,
        syn_attribute,
        syn_added,
        syn_removed,
    };

    // Composable text attributes (a bitmask, not a single choice).
    enum class text_attr : std::uint8_t {
        none      = 0,
        bold      = 1U << 0U,
        italic    = 1U << 1U,
        underline = 1U << 2U,
        strike    = 1U << 3U,
        dim       = 1U << 4U,
    };

    constexpr text_attr operator|(text_attr a, text_attr b) noexcept {
        return static_cast<text_attr>(
          static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b));
    }

    constexpr text_attr operator&(text_attr a, text_attr b) noexcept {
        return static_cast<text_attr>(
          static_cast<std::uint8_t>(a) & static_cast<std::uint8_t>(b));
    }

    constexpr text_attr& operator|=(text_attr& a, text_attr b) noexcept {
        a = a | b;
        return a;
    }

    [[nodiscard]] constexpr bool has_attr(text_attr set, text_attr flag) noexcept {
        return static_cast<std::uint8_t>(set & flag) != 0;
    }

    struct text_run {
        std::string             text;
        role                    style = role::base;
        text_attr               attrs = text_attr::none;
        std::optional<std::string> href;
        std::optional<role>     background;
    };

} // namespace dana::ui
