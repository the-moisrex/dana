#pragma once

// A double-buffered cell screen and a diffing renderer. The app draws into a
// `screen`; `renderer::flush` emits only the cells that changed, so a frame is
// cheap and a headless snapshot is just the grid.

#include "../types.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dana::tui {

    enum struct [[nodiscard]] color_mode : std::uint8_t {
        truecolor,
        ansi256,
        ansi16,
    };

    class screen {
      public:
        screen() = default;
        screen(int width, int height);

        void resize(int width, int height);

        [[nodiscard]] int width() const {
            return width_;
        }

        [[nodiscard]] int height() const {
            return height_;
        }

        void clear(style const& st = {});
        void put(int x, int y, char32_t ch, style const& st);
        void text(int x, int y, std::string_view utf8, style const& st, int max_width = -1);
        void fill(rect const& area, char32_t ch, style const& st);
        void hline(int x, int y, int width, char32_t ch, style const& st);
        void vline(int x, int y, int height, char32_t ch, style const& st);

        [[nodiscard]] cell const& at(int x, int y) const;
        [[nodiscard]] cell&       at(int x, int y);

        // Plain text dump (one line per row), used by --snapshot and tests.
        [[nodiscard]] std::string to_text() const;

      private:
        int               width_  = 0;
        int               height_ = 0;
        std::vector<cell> cells_;
    };

    class renderer {
      public:
        explicit renderer(color_mode mode = color_mode::truecolor) : mode_(mode) {}

        void flush(int fd, screen const& frame, bool cursor_visible, int cursor_x, int cursor_y);

        // Throw away the diff baseline so the next flush repaints every cell.
        // Used when the view scrolled, where terminal-side shifts can leave
        // stale cells behind a pure diff.
        void invalidate() {
            has_previous_ = false;
        }

      private:
        color_mode mode_;
        screen     previous_;
        bool       has_previous_       = false;
        bool       previous_cursor_on_ = false;
    };

    [[nodiscard]] color_mode detect_color_mode() noexcept;

} // namespace dana::tui
