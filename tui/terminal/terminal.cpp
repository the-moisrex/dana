#include "terminal.hpp"

#include <cerrno>
#include <clocale>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

namespace dana::tui {

    namespace {

        termios g_saved{};
        bool    g_saved_valid = false;

        std::sig_atomic_t volatile g_quit = 0;
        int g_winch_fd                    = -1;

        extern "C" void on_winch(int) {
            if (g_winch_fd >= 0) {
                char const byte = 1;
                // async-signal-safe: write to a non-blocking pipe.
                (void) ::write(g_winch_fd, &byte, 1);
            }
        }

        extern "C" void on_terminate(int) {
            g_quit = 1;
        }

        void write_all(int fd, std::string_view bytes) {
            std::size_t offset = 0;
            while (offset < bytes.size()) {
                ssize_t const count = ::write(fd, bytes.data() + offset, bytes.size() - offset);
                if (count > 0) {
                    offset += static_cast<std::size_t>(count);
                    continue;
                }
                if (count == 0) {
                    return;
                }
                if (errno == EINTR) {
                    continue;
                }
                // stdout shares its description with the non-blocking stdin, so
                // wait for room instead of dropping terminal mode changes.
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    pollfd descriptor{.fd = fd, .events = POLLOUT, .revents = 0};
                    int    ready = -1;
                    do {
                        ready = ::poll(&descriptor, 1, -1);
                    } while (ready < 0 && errno == EINTR);
                    if (ready < 0 || (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                        return;
                    }
                    continue;
                }
                return;
            }
        }

    } // namespace

    terminal_session::~terminal_session() {
        stop();
    }

    bool terminal_session::quit_requested() {
        return g_quit != 0;
    }

    void terminal_session::reset_quit() {
        g_quit = 0;
    }

    bool terminal_session::start(std::string& error) {
        if (active_) {
            return true;
        }
        // wcwidth() only reports East Asian widths once a UTF-8 locale is active.
        (void) std::setlocale(LC_ALL, "");
        if (::isatty(STDIN_FILENO) == 0 || ::isatty(STDOUT_FILENO) == 0) {
            error = "dana-tui: stdin and stdout must be a terminal";
            return false;
        }
        if (::tcgetattr(STDIN_FILENO, &g_saved) != 0) {
            error = std::string("dana-tui: tcgetattr: ") + std::strerror(errno);
            return false;
        }
        g_saved_valid = true;

        termios raw      = g_saved;
        raw.c_iflag     &= static_cast<tcflag_t>(~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON));
        raw.c_oflag     &= static_cast<tcflag_t>(~OPOST);
        raw.c_lflag     &= static_cast<tcflag_t>(~(ECHO | ECHONL | ICANON | ISIG | IEXTEN));
        raw.c_cflag     &= static_cast<tcflag_t>(~(CSIZE | PARENB));
        raw.c_cflag     |= CS8;
        raw.c_cc[VMIN]   = 0;
        raw.c_cc[VTIME]  = 0;
        if (::tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) {
            error = std::string("dana-tui: tcsetattr: ") + std::strerror(errno);
            return false;
        }

        int const flags = ::fcntl(STDIN_FILENO, F_GETFL, 0);
        if (flags >= 0) {
            (void) ::fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK);
        }

        if (::pipe2(winch_pipe_, O_NONBLOCK | O_CLOEXEC) != 0) {
            error = std::string("dana-tui: pipe2: ") + std::strerror(errno);
            return false;
        }
        g_winch_fd = winch_pipe_[1];

        struct sigaction action{};
        action.sa_handler = on_winch;
        ::sigemptyset(&action.sa_mask);
        action.sa_flags = SA_RESTART;
        ::sigaction(SIGWINCH, &action, nullptr);

        struct sigaction term{};
        term.sa_handler = on_terminate;
        ::sigemptyset(&term.sa_mask);
        term.sa_flags = SA_RESTART;
        ::sigaction(SIGTERM, &term, nullptr);
        ::sigaction(SIGHUP, &term, nullptr);

        update_size();
        write_all(STDOUT_FILENO, "\x1b[?1049h\x1b[?25l\x1b[?2004h\x1b[H\x1b[2J");
        // Ask for extended key reporting so Shift+Enter is distinguishable from
        // Enter: xterm modifyOtherKeys level 2 plus the kitty keyboard protocol
        // (flag 1). Terminals that do not know a sequence simply ignore it.
        write_all(STDOUT_FILENO, "\x1b[>4;2m\x1b[>1u");
        active_ = true;
        query_palette();
        return true;
    }

    void terminal_session::stop() {
        if (!active_) {
            return;
        }
        write_all(STDOUT_FILENO,
                  "\x1b[0m\x1b[>4;0m\x1b[<u\x1b[?1006l\x1b[?1003l\x1b[?1002l\x1b[?1000l\x1b[?2004l\x1b[?7h\x1b[?"
                  "25h\x1b[?1049l");
        if (g_saved_valid) {
            (void) ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_saved);
            g_saved_valid = false;
        }
        g_winch_fd = -1;
        if (winch_pipe_[0] >= 0) {
            ::close(winch_pipe_[0]);
            winch_pipe_[0] = -1;
        }
        if (winch_pipe_[1] >= 0) {
            ::close(winch_pipe_[1]);
            winch_pipe_[1] = -1;
        }
        active_         = false;
        escape_pending_ = false;
        palette_        = {};
        pending_input_.clear();
    }

    int terminal_session::input_fd() const {
        return STDIN_FILENO;
    }

    int terminal_session::resize_fd() const {
        return winch_pipe_[0];
    }

    bool terminal_session::read_input(std::vector<key_event>& events) {
        char          buffer[4096];
        ssize_t const count = ::read(STDIN_FILENO, buffer, sizeof(buffer));
        if (count < 0) {
            return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
        }
        if (count == 0) {
            return false;
        }
        std::string chunk;
        if (!pending_input_.empty()) {
            chunk = std::move(pending_input_);
            pending_input_.clear();
        }
        chunk.append(buffer, static_cast<std::size_t>(count));
        auto decoded = decoder_.feed(chunk);
        for (auto& event : decoded) {
            events.push_back(std::move(event));
        }
        // A read that leaves a lone ESC buffered starts a fresh timeout, even
        // when the previous ESC was just consumed (split ESC ESC).
        if (decoder_.pending_escape()) {
            escape_pending_       = true;
            escape_pending_since_ = std::chrono::steady_clock::now();
        } else {
            escape_pending_ = false;
        }
        return true;
    }

    void terminal_session::flush_pending_input(std::vector<key_event>& events) {
        if (!escape_pending_) {
            return;
        }
        // Wait a short window for the second byte of an Alt+<key> sequence
        // (ESC DEL for Alt+Backspace) before treating the ESC as a plain key.
        auto const elapsed = std::chrono::steady_clock::now() - escape_pending_since_;
        if (elapsed < kEscapeTimeout) {
            return;
        }
        escape_pending_ = false;
        for (auto& event : decoder_.flush_pending()) {
            events.push_back(std::move(event));
        }
    }

    int terminal_session::poll_timeout_ms(int fallback_ms) const {
        if (!escape_pending_) {
            return fallback_ms;
        }
        auto const elapsed = std::chrono::steady_clock::now() - escape_pending_since_;
        if (elapsed >= kEscapeTimeout) {
            return 0;
        }
        auto const remaining = std::chrono::duration_cast<std::chrono::milliseconds>(kEscapeTimeout - elapsed);
        int const  ms        = remaining.count() <= 0 ? 1 : static_cast<int>(remaining.count());
        return ms < fallback_ms ? ms : fallback_ms;
    }

    bool terminal_session::consume_resize() {
        char buffer[64];
        bool changed = false;
        while (::read(winch_pipe_[0], buffer, sizeof(buffer)) > 0) {
            changed = true;
        }
        if (changed) {
            update_size();
        }
        return changed;
    }

    void terminal_session::query_palette() {
        palette_ = {};
        write_all(STDOUT_FILENO, terminal_color_query());

        std::string pending;
        auto const  initial_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(60);
        auto        deadline         = initial_deadline;
        for (;;) {
            auto const now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                break;
            }
            auto const remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
            pollfd     descriptor{.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
            int const  ready = ::poll(&descriptor, 1, remaining <= 0 ? 0 : static_cast<int>(remaining));
            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (ready == 0) {
                break;
            }
            char          buffer[4096];
            ssize_t const count = ::read(STDIN_FILENO, buffer, sizeof(buffer));
            if (count > 0) {
                pending.append(buffer, static_cast<std::size_t>(count));
                consume_palette_responses(pending, palette_);
                if (complete(palette_)) {
                    break;
                }
                // Give the rest of a partial reply a short window, then stop
                // waiting so a terminal that only answers some queries does not
                // delay startup for the full timeout.
                auto const idle = std::chrono::steady_clock::now() + std::chrono::milliseconds(15);
                deadline        = idle < initial_deadline ? idle : initial_deadline;
                continue;
            }
            if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
                continue;
            }
            break;
        }
        if (!pending.empty()) {
            pending_input_.append(pending);
        }
    }

    void terminal_session::update_size() {
        winsize size{};
        if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_col > 0 && size.ws_row > 0) {
            width_  = size.ws_col;
            height_ = size.ws_row;
        }
    }

    void terminal_session::write(std::string_view bytes) {
        write_all(STDOUT_FILENO, bytes);
    }

    void terminal_session::set_mouse(bool enabled) {
        if (!active_) {
            return;
        }
        // 1003 reports pointer motion (needed for tab hover) and drags (needed
        // for in-app text selection); 1000 only reports clicks and the wheel.
        write_all(STDOUT_FILENO, enabled ? "\x1b[?1003h\x1b[?1006h" : "\x1b[?1006l\x1b[?1003l\x1b[?1002l\x1b[?1000l");
    }

} // namespace dana::tui
