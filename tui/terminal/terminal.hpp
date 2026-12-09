#pragma once

// Owns the terminal: raw mode, the alternate screen, resize notifications and
// non-blocking key reads. RAII: destroying the session always restores the tty,
// even after an exception.

#include "../types.hpp"
#include "keys.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace dana::tui {

    class terminal_session {
      public:
        terminal_session() = default;
        ~terminal_session();

        terminal_session(terminal_session const&)            = delete;
        terminal_session& operator=(terminal_session const&) = delete;

        bool start(std::string& error);
        void stop();

        [[nodiscard]] bool active() const {
            return active_;
        }

        [[nodiscard]] int input_fd() const;
        [[nodiscard]] int resize_fd() const;

        // Non-blocking. Returns false on EOF.
        bool read_input(std::vector<key_event>& events);
        bool consume_resize();

        // Re-read the window size. Cheap enough to call every frame, which keeps
        // the view correct even if a SIGWINCH notification is missed.
        void refresh_size() {
            update_size();
        }

        [[nodiscard]] int width() const {
            return width_;
        }

        [[nodiscard]] int height() const {
            return height_;
        }

        // Used by --snapshot, which renders without a tty.
        void set_size(int width, int height) {
            width_  = width;
            height_ = height;
        }

        void write(std::string_view bytes);

        // Mouse reporting is off by default so the terminal's own selection and
        // copy keep working. Enabling it turns on wheel events (and captures
        // clicks) until it is disabled again.
        void set_mouse(bool enabled);

        // Set by SIGTERM/SIGHUP.
        [[nodiscard]] static bool quit_requested();
        static void               reset_quit();

      private:
        void update_size();

        bool        active_        = false;
        int         winch_pipe_[2] = {-1, -1};
        int         width_         = 80;
        int         height_        = 24;
        key_decoder decoder_;
    };

} // namespace dana::tui
