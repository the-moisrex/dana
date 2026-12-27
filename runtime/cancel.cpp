#include "cancel.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <unistd.h>

namespace dana {

    namespace {

        std::atomic<bool>  g_interrupted{false};
        std::array<int, 2> g_interrupt_pipe{-1, -1};

        void interrupt_handler(int /*signum*/) {
            g_interrupted.store(true, std::memory_order_relaxed);
            if (g_interrupt_pipe[1] >= 0) {
                char const byte = 1;
                auto const rc   = ::write(g_interrupt_pipe[1], &byte, 1);
                (void) rc;
            }
        }

    } // namespace

    bool interrupt_requested() noexcept {
        return g_interrupted.load(std::memory_order_relaxed);
    }

    void reset_interrupt() noexcept {
        g_interrupted.store(false, std::memory_order_relaxed);
    }

    int install_interrupt_handlers() {
        if (g_interrupt_pipe[0] < 0) {
            std::array<int, 2> fds{-1, -1};
            if (::pipe2(fds.data(), O_NONBLOCK | O_CLOEXEC) == 0) {
                g_interrupt_pipe[0] = fds[0];
                g_interrupt_pipe[1] = fds[1];
            }
        }
        struct sigaction action{};
        action.sa_handler = &interrupt_handler;
        sigemptyset(&action.sa_mask);
        action.sa_flags = 0;
        ::sigaction(SIGINT, &action, nullptr);
        ::sigaction(SIGTERM, &action, nullptr);
        return g_interrupt_pipe[0];
    }

    int interrupt_pipe_fd() noexcept {
        return g_interrupt_pipe[0];
    }

    void drain_interrupt_pipe() noexcept {
        if (g_interrupt_pipe[0] < 0) {
            return;
        }
        std::array<char, 64> buffer{};
        while (::read(g_interrupt_pipe[0], buffer.data(), buffer.size()) > 0) {}
    }

} // namespace dana
