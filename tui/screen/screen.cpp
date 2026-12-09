#include "screen.hpp"

#include "../text.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <poll.h>
#include <string>
#include <string_view>
#include <unistd.h>

namespace dana::tui {

    namespace {

        // Write every byte, waiting for the terminal to drain when the output
        // buffer is full. stdout shares its open file description with stdin,
        // which the terminal session puts in non-blocking mode, so a plain
        // write() can return EAGAIN mid-frame. Dropping the rest of the frame
        // leaves the bottom of the screen blank; block until it fits instead.
        bool write_all(int fd, std::string_view bytes) {
            std::size_t offset = 0;
            while (offset < bytes.size()) {
                ssize_t const count = ::write(fd, bytes.data() + offset, bytes.size() - offset);
                if (count > 0) {
                    offset += static_cast<std::size_t>(count);
                    continue;
                }
                if (count == 0) {
                    return false;
                }
                if (errno == EINTR) {
                    continue;
                }
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    pollfd descriptor{fd, POLLOUT, 0};
                    int    ready = -1;
                    do {
                        ready = ::poll(&descriptor, 1, -1);
                    } while (ready < 0 && errno == EINTR);
                    if (ready < 0 || (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                        return false;
                    }
                    continue;
                }
                return false;
            }
            return true;
        }

        int nearest_ansi256(std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept {
            // 6x6x6 colour cube (16..231) plus the 24-step grey ramp (232..255).
            auto const to_cube = [](std::uint8_t value) {
                return static_cast<int>((static_cast<int>(value) * 5 + 127) / 255);
            };
            int const cr   = to_cube(r);
            int const cg   = to_cube(g);
            int const cb   = to_cube(b);
            int const cube = 16 + 36 * cr + 6 * cg + cb;

            int const grey_avg  = (static_cast<int>(r) + static_cast<int>(g) + static_cast<int>(b)) / 3;
            int const grey_step = grey_avg > 238 ? 23 : (grey_avg - 3) / 10;

            auto const distance = [](int rr, int gg, int bb, int cr2, int cg2, int cb2) {
                int const dr = rr - cr2;
                int const dg = gg - cg2;
                int const db = bb - cb2;
                return dr * dr + dg * dg + db * db;
            };
            int const cube_r = cr == 0 ? 0 : 55 + cr * 40;
            int const cube_g = cg == 0 ? 0 : 55 + cg * 40;
            int const cube_b = cb == 0 ? 0 : 55 + cb * 40;
            int const grey_v = 8 + std::clamp(grey_step, 0, 23) * 10;
            if (distance(r, g, b, grey_v, grey_v, grey_v) < distance(r, g, b, cube_r, cube_g, cube_b)) {
                return 232 + std::clamp(grey_step, 0, 23);
            }
            return cube;
        }

        int nearest_ansi16(std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept {
            static constexpr int palette[16][3] = {
              {  0,   0,   0},
              {128,   0,   0},
              {  0, 128,   0},
              {128, 128,   0},
              {  0,   0, 128},
              {128,   0, 128},
              {  0, 128, 128},
              {192, 192, 192},
              {128, 128, 128},
              {255,   0,   0},
              {  0, 255,   0},
              {255, 255,   0},
              {  0,   0, 255},
              {255,   0, 255},
              {  0, 255, 255},
              {255, 255, 255},
            };
            int best      = 0;
            int best_dist = 1 << 30;
            for (int index = 0; index < 16; ++index) {
                int const dr   = static_cast<int>(r) - palette[index][0];
                int const dg   = static_cast<int>(g) - palette[index][1];
                int const db   = static_cast<int>(b) - palette[index][2];
                int const dist = dr * dr + dg * dg + db * db;
                if (dist < best_dist) {
                    best_dist = dist;
                    best      = index;
                }
            }
            return best;
        }

        void append_color(std::string& out, color const& value, bool background, color_mode mode) {
            std::string_view const lead = background ? "48" : "38";
            switch (value.type) {
                case color::kind::def: out += background ? "49" : "39"; return;
                case color::kind::indexed:
                    out += lead;
                    out += ";5;";
                    out += std::to_string(value.index);
                    return;
                case color::kind::rgb: break;
            }
            switch (mode) {
                case color_mode::truecolor:
                    out += lead;
                    out += ";2;";
                    out += std::to_string(value.r);
                    out += ';';
                    out += std::to_string(value.g);
                    out += ';';
                    out += std::to_string(value.b);
                    return;
                case color_mode::ansi256: {
                    int const index  = nearest_ansi256(value.r, value.g, value.b);
                    out             += lead;
                    out             += ";5;";
                    out             += std::to_string(index);
                    return;
                }
                case color_mode::ansi16: {
                    int const index  = nearest_ansi16(value.r, value.g, value.b);
                    out             += background ? "4" : "3";
                    if (index >= 8) {
                        out += '8';
                        out += std::to_string(index - 8);
                    } else {
                        out += std::to_string(index);
                    }
                    return;
                }
            }
        }

        std::string sgr(style const& st, color_mode mode) {
            std::string out = "\x1b[0";
            if ((st.attrs & attr_bold) != 0) {
                out += ";1";
            }
            if ((st.attrs & attr_dim) != 0) {
                out += ";2";
            }
            if ((st.attrs & attr_italic) != 0) {
                out += ";3";
            }
            if ((st.attrs & attr_underline) != 0) {
                out += ";4";
            }
            if ((st.attrs & attr_reverse) != 0) {
                out += ";7";
            }
            if ((st.attrs & attr_strike) != 0) {
                out += ";9";
            }
            out += ';';
            append_color(out, st.fg, false, mode);
            out += ';';
            append_color(out, st.bg, true, mode);
            out += 'm';
            return out;
        }

    } // namespace

    screen::screen(int width, int height) {
        resize(width, height);
    }

    void screen::resize(int width, int height) {
        width_  = std::max(0, width);
        height_ = std::max(0, height);
        cells_.assign(static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_), cell{});
    }

    void screen::clear(style const& st) {
        cell blank;
        blank.st = st;
        std::fill(cells_.begin(), cells_.end(), blank);
    }

    void screen::put(int x, int y, char32_t ch, style const& st) {
        if (x < 0 || y < 0 || x >= width_ || y >= height_) {
            return;
        }
        int const width = codepoint_width(ch);
        if (width <= 0) {
            return;
        }
        auto& target =
          cells_[static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) + static_cast<std::size_t>(x)];
        target.ch   = ch;
        target.st   = st;
        target.cont = false;
        if (width == 2 && x + 1 < width_) {
            auto& continuation =
              cells_[static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) + static_cast<std::size_t>(x) + 1];
            continuation.ch   = U' ';
            continuation.st   = st;
            continuation.cont = true;
        }
    }

    void screen::text(int x, int y, std::string_view utf8, style const& st, int max_width) {
        int column = x;
        for (char32_t const cp : decode_utf8(utf8)) {
            int const width = codepoint_width(cp);
            if (width <= 0) {
                continue;
            }
            if (max_width >= 0 && column - x + width > max_width) {
                break;
            }
            put(column, y, cp, st);
            column += width;
        }
    }

    void screen::fill(rect const& area, char32_t ch, style const& st) {
        for (int y = area.y; y < area.y + area.h; ++y) {
            for (int x = area.x; x < area.x + area.w; ++x) {
                put(x, y, ch, st);
            }
        }
    }

    void screen::hline(int x, int y, int width, char32_t ch, style const& st) {
        for (int index = 0; index < width; ++index) {
            put(x + index, y, ch, st);
        }
    }

    void screen::vline(int x, int y, int height, char32_t ch, style const& st) {
        for (int index = 0; index < height; ++index) {
            put(x, y + index, ch, st);
        }
    }

    cell const& screen::at(int x, int y) const {
        static cell const blank;
        if (x < 0 || y < 0 || x >= width_ || y >= height_) {
            return blank;
        }
        return cells_[static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) + static_cast<std::size_t>(x)];
    }

    cell& screen::at(int x, int y) {
        static cell blank;
        if (x < 0 || y < 0 || x >= width_ || y >= height_) {
            return blank;
        }
        return cells_[static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) + static_cast<std::size_t>(x)];
    }

    std::string screen::to_text() const {
        std::string out;
        for (int y = 0; y < height_; ++y) {
            for (int x = 0; x < width_; ++x) {
                cell const& value = at(x, y);
                if (value.cont) {
                    continue;
                }
                out += encode_utf8(value.ch);
            }
            out += '\n';
        }
        return out;
    }

    void renderer::flush(int fd, screen const& frame, bool cursor_visible, int cursor_x, int cursor_y) {
        std::string out;

        // Disable autowrap while painting: writing the bottom-right cell must not
        // scroll the terminal, which would desynchronise the diff baseline and
        // leave stale lines behind.
        out += "\x1b[?7l";

        bool const full = !has_previous_ || previous_.width() != frame.width() || previous_.height() != frame.height();
        if (full) {
            out += "\x1b[0m\x1b[H\x1b[2J";
        }

        style current{};
        bool  style_set = false;
        int   last_x    = -1;
        int   last_y    = -1;
        auto  move_to   = [&](int x, int y) {
            out += "\x1b[";
            out += std::to_string(y + 1);
            out += ';';
            out += std::to_string(x + 1);
            out += 'H';
        };

        for (int y = 0; y < frame.height(); ++y) {
            for (int x = 0; x < frame.width(); ++x) {
                cell const& next = frame.at(x, y);
                if (next.cont) {
                    continue;
                }
                // Never write the bottom-right cell (or a wide glyph that would
                // spill into it). Some terminals scroll the screen when the
                // last cell of the last row is touched, even with autowrap
                // disabled, which shifts every row up and desyncs the diff
                // baseline (leaving the bottom of the view blank).
                if (y == frame.height() - 1 && x + codepoint_width(next.ch) >= frame.width()) {
                    continue;
                }
                if (!full) {
                    cell const& old = previous_.at(x, y);
                    if (old == next) {
                        continue;
                    }
                }
                // Only move when the next cell is not the one after the last
                // drawn cell; contiguous runs then emit as plain text.
                if (last_x + 1 != x || last_y != y) {
                    move_to(x, y);
                }
                if (!style_set || !(current == next.st)) {
                    out       += sgr(next.st, mode_);
                    current    = next.st;
                    style_set  = true;
                }
                out    += encode_utf8(next.ch);
                last_x  = x + codepoint_width(next.ch) - 1;
                last_y  = y;
            }
        }

        if (cursor_visible) {
            move_to(std::max(0, cursor_x), std::max(0, cursor_y));
            if (!previous_cursor_on_) {
                out += "\x1b[?25h";
            }
        } else if (previous_cursor_on_) {
            out += "\x1b[?25l";
        }

        out += "\x1b[?7h";

        bool const written = write_all(fd, out);

        if (written) {
            previous_           = frame;
            has_previous_       = true;
            previous_cursor_on_ = cursor_visible;
        } else {
            // A partial write (e.g. interrupted by SIGWINCH/SIGCHLD) leaves the
            // terminal out of sync with the cached frame. Drop the baseline so
            // the next flush repaints everything instead of skipping the cells
            // that never made it to the screen.
            has_previous_ = false;
        }
    }

    color_mode detect_color_mode() {
        char const* colorterm = std::getenv("COLORTERM");
        if (colorterm != nullptr) {
            std::string_view const value(colorterm);
            if (value.find("truecolor") != std::string_view::npos || value.find("24bit") != std::string_view::npos) {
                return color_mode::truecolor;
            }
        }
        char const* term = std::getenv("TERM");
        if (term != nullptr) {
            std::string_view const value(term);
            if (value.find("256") != std::string_view::npos) {
                return color_mode::ansi256;
            }
        }
        return color_mode::ansi16;
    }

} // namespace dana::tui
