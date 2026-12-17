#pragma once

// The TUI's value types: colors, cell styles, the screen cell, rectangles and
// decoded input events. Nothing here knows about the engine; this header is the
// bottom of the `tui/` dependency graph.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dana::tui {

    // A terminal color. `def` means "the terminal's own default" (SGR 39/49),
    // so a theme can leave the background alone when it wants to.
    struct [[nodiscard]] color {
        enum struct kind : std::uint8_t {
            def,
            indexed,
            rgb,
        } type             = kind::def;
        std::uint8_t index = 0;
        std::uint8_t r     = 0;
        std::uint8_t g     = 0;
        std::uint8_t b     = 0;

        [[nodiscard]] static color def() noexcept {
            return {};
        }

        [[nodiscard]] static color idx(std::uint8_t const value) noexcept {
            color out;
            out.type  = kind::indexed;
            out.index = value;
            return out;
        }

        [[nodiscard]] static color
        rgb(std::uint8_t const red, std::uint8_t const green, std::uint8_t const blue) noexcept {
            color out;
            out.type = kind::rgb;
            out.r    = red;
            out.g    = green;
            out.b    = blue;
            return out;
        }

        friend bool operator==(color const&, color const&) noexcept = default;
    };

    enum : std::uint8_t {
        attr_bold      = 1U << 0U,
        attr_dim       = 1U << 1U,
        attr_italic    = 1U << 2U,
        attr_underline = 1U << 3U,
        attr_reverse   = 1U << 4U,
        attr_strike    = 1U << 5U,
    };

    struct [[nodiscard]] style {
        color        fg{};
        color        bg{};
        std::uint8_t attrs = 0;

        // todo: either make these free functions, or make them the member fields above private.
        [[nodiscard]] style with_fg(color const& value) const noexcept {
            style out = *this;
            out.fg    = value;
            return out;
        }

        [[nodiscard]] style with_bg(color const& value) const noexcept {
            style out = *this;
            out.bg    = value;
            return out;
        }

        [[nodiscard]] style with_attrs(std::uint8_t const value) const noexcept {
            style out  = *this;
            out.attrs |= value;
            return out;
        }

        friend bool operator==(style const&, style const&) = default;
    };

    // One screen cell. `cont` marks the second half of a double-width glyph so
    // the renderer never emits it twice.
    struct [[nodiscard]] cell {
        char32_t ch = U' ';
        style    st{};
        bool     cont = false;

        friend bool operator==(cell const&, cell const&) = default;
    };

    struct [[nodiscard]] rect {
        int x = 0;
        int y = 0;
        int w = 0;
        int h = 0;

        // todo: either make these free functions, or make them the member fields above private.
        [[nodiscard]] bool contains(int px, int py) const noexcept {
            return px >= x && py >= y && px < x + w && py < y + h;
        }
    };

    enum struct [[nodiscard]] key_kind : std::uint8_t {
        character,
        enter,
        tab,
        backtab,
        backspace,
        escape,
        up,
        down,
        left,
        right,
        home,
        end,
        page_up,
        page_down,
        del,
        insert,
        f1,
        f2,
        f3,
        f4,
        f5,
        f6,
        f7,
        f8,
        f9,
        f10,
        f11,
        f12,
        paste,
        mouse,
        resize,
        unknown,
    };

    enum : std::uint8_t {
        mod_ctrl  = 1U << 0U,
        mod_alt   = 1U << 1U,
        mod_shift = 1U << 2U,
    };

    struct [[nodiscard]] mouse_event {
        int  x         = 0;
        int  y         = 0;
        int  button    = 0;
        bool press     = false;
        bool motion    = false; // drag while a button is held
        bool wheel     = false;
        int  wheel_dir = 0;     // -1 up, +1 down
    };

    struct [[nodiscard]] key_event {
        key_kind     kind = key_kind::unknown;
        char32_t     ch   = 0;
        std::uint8_t mods = 0;
        std::string  paste;
        mouse_event  mouse;
    };

    // ---- UTF-8 / width helpers (text.cpp) ---------------------------------

    [[nodiscard]] std::string           encode_utf8(char32_t codepoint);
    [[nodiscard]] std::vector<char32_t> decode_utf8(std::string_view text);
    [[nodiscard]] int                   codepoint_width(char32_t codepoint);
    [[nodiscard]] int                   visible_width(std::string_view text);

    // Move a byte offset to the previous/next codepoint boundary.
    [[nodiscard]] std::size_t prev_codepoint(std::string_view text, std::size_t offset);
    [[nodiscard]] std::size_t next_codepoint(std::string_view text, std::size_t offset);

} // namespace dana::tui
