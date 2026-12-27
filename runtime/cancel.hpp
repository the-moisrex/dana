#pragma once

// Cooperative cancellation for coroutine middleware. A `cancel_source` owns the
// shared flag and callbacks; `cancel_token` is the copyable read side placed in
// a context/executor and handed to blocking boundaries. Cancellation is
// cooperative: awaitables check the token and throw `cancelled_error`, and
// registered callbacks wake or kill whatever is blocked.

#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

namespace dana {

    // Process-wide interrupt flag set by the SIGINT/SIGTERM handler. Any
    // `cancel_token` observes it in addition to its own cancel source, so
    // blocking boundaries that poll a token stop on Ctrl+C without needing a
    // callback to run from signal context.
    [[nodiscard]] bool interrupt_requested() noexcept;
    void               reset_interrupt() noexcept;
    // Installs SIGINT/SIGTERM handlers and returns the non-blocking self-pipe
    // read end (or -1 when unavailable) so an event loop can wake promptly.
    int               install_interrupt_handlers();
    [[nodiscard]] int interrupt_pipe_fd() noexcept;
    void              drain_interrupt_pipe() noexcept;

    struct [[nodiscard]] cancelled_error : std::runtime_error {
        cancelled_error() : std::runtime_error("cancelled") {}
    };

    class [[nodiscard]] cancel_state {
      public:
        void cancel() {
            std::vector<std::function<void()>> callbacks;
            {
                std::scoped_lock const lock(m_mutex);
                if (m_cancelled) {
                    return;
                }
                m_cancelled = true;
                callbacks.reserve(m_callbacks.size());
                for (auto& entry : m_callbacks) {
                    callbacks.push_back(std::move(entry.second));
                }
                m_callbacks.clear();
            }
            for (auto const& callback : callbacks) {
                if (callback) {
                    callback();
                }
            }
        }

        [[nodiscard]] bool cancelled() const noexcept {
            std::scoped_lock const lock(m_mutex);
            return m_cancelled;
        }

        [[nodiscard]] std::size_t subscribe(std::function<void()> callback) {
            if (!callback) {
                return 0;
            }
            std::scoped_lock const lock(m_mutex);
            if (m_cancelled) {
                // Invoke outside the lock below by returning a sentinel.
                auto const id = m_next++;
                m_callbacks.emplace_back(id, std::move(callback));
                return id;
            }
            auto const id = m_next++;
            m_callbacks.emplace_back(id, std::move(callback));
            return id;
        }

        void unsubscribe(std::size_t const id) {
            if (id == 0) {
                return;
            }
            std::scoped_lock const lock(m_mutex);
            for (auto it = m_callbacks.begin(); it != m_callbacks.end(); ++it) {
                if (it->first == id) {
                    m_callbacks.erase(it);
                    return;
                }
            }
        }

        void fire_pending() {
            std::vector<std::function<void()>> callbacks;
            {
                std::scoped_lock const lock(m_mutex);
                if (!m_cancelled) {
                    return;
                }
                callbacks.reserve(m_callbacks.size());
                for (auto& entry : m_callbacks) {
                    callbacks.push_back(std::move(entry.second));
                }
                m_callbacks.clear();
            }
            for (auto const& callback : callbacks) {
                if (callback) {
                    callback();
                }
            }
        }

      private:
        mutable std::mutex                                         m_mutex;
        bool                                                       m_cancelled = false;
        std::size_t                                                m_next      = 1;
        std::vector<std::pair<std::size_t, std::function<void()>>> m_callbacks;
    };

    class [[nodiscard]] cancel_token {
      public:
        cancel_token() = default;

        explicit cancel_token(std::shared_ptr<cancel_state> state) : m_state(std::move(state)) {}

        [[nodiscard]] bool valid() const noexcept {
            return m_state != nullptr;
        }

        [[nodiscard]] bool cancelled() const noexcept {
            return (m_state != nullptr && m_state->cancelled()) || interrupt_requested();
        }

        void throw_if_cancelled() const {
            if (cancelled()) {
                throw cancelled_error{};
            }
        }

        [[nodiscard]] std::size_t on_cancel(std::function<void()> const& callback) const {
            if (m_state == nullptr) {
                if (callback && interrupt_requested()) {
                    callback();
                }
                return 0;
            }
            auto const id = m_state->subscribe(callback);
            if (m_state->cancelled()) {
                m_state->fire_pending();
            } else if (callback && interrupt_requested()) {
                callback();
            }
            return id;
        }

        void remove_callback(std::size_t const id) const {
            if (m_state != nullptr) {
                m_state->unsubscribe(id);
            }
        }

      private:
        std::shared_ptr<cancel_state> m_state;
    };

    class [[nodiscard]] cancel_source {
      public:
        cancel_source() : m_state(std::make_shared<cancel_state>()) {}

        [[nodiscard]] cancel_token token() const noexcept {
            return cancel_token{m_state};
        }

        void cancel() {
            m_state->cancel();
        }

        [[nodiscard]] bool cancelled() const noexcept {
            return m_state->cancelled();
        }

      private:
        std::shared_ptr<cancel_state> m_state;
    };

    // Convenience RAII registration that removes the callback before the token
    // outlives the captured state.
    class [[nodiscard]] cancel_subscription {
      public:
        cancel_subscription() = default;

        cancel_subscription(cancel_token token, std::function<void()> const& callback)
          : m_token(std::move(token)),
            m_id(m_token.on_cancel(callback)) {}

        cancel_subscription(cancel_subscription const&)            = delete;
        cancel_subscription& operator=(cancel_subscription const&) = delete;

        cancel_subscription(cancel_subscription&& other) noexcept
          : m_token(std::move(other.m_token)),
            m_id(std::exchange(other.m_id, 0)) {}

        cancel_subscription& operator=(cancel_subscription&& other) noexcept {
            if (this != &other) {
                reset();
                m_token = std::move(other.m_token);
                m_id    = std::exchange(other.m_id, 0);
            }
            return *this;
        }

        ~cancel_subscription() {
            reset();
        }

        void reset() {
            if (m_id != 0) {
                m_token.remove_callback(m_id);
                m_id = 0;
            }
        }

      private:
        cancel_token m_token;
        std::size_t  m_id = 0;
    };

} // namespace dana
