#include "bridge.hpp"

#include <utility>

namespace dana::agents {
    namespace {

        // Shared transport adapter: turns a borrowed session plus the loop's
        // output callbacks into the bridge operations. The chat/API subclasses
        // differ only in how tool results are appended.
        struct [[nodiscard]] session_bridge : bridge {
            session_bridge(ai::sink_session& session, bridge_io wiring) : m_session(session), m_io(std::move(wiring)) {}

            [[nodiscard]] ai::turn_result send(std::string_view                             prompt,
                                               std::function<std::string(std::string_view)> summarize) override {
                if (m_session.chat == nullptr || m_session.instance == nullptr) {
                    ai::turn_result failed;
                    failed.status  = 1;
                    failed.failure = ai::turn_failure::other;
                    return failed;
                }
                ai::turn_options options = ai::make_turn_options(m_session.options, *m_session.chat);
                options.summarize        = std::move(summarize);
                if (m_io.on_event) {
                    options.on_event = [this](ai::stream_event const& event) {
                        m_io.on_event(event);
                    };
                }
                auto const out = [this](std::string_view const chunk) {
                    if (m_io.out) {
                        m_io.out(chunk);
                    }
                };
                auto const err = [this](std::string_view const chunk) {
                    if (m_io.err) {
                        m_io.err(chunk);
                    }
                };
                return ai::run_turn(*m_session.chat, *m_session.instance, prompt, options, out, err);
            }

            [[nodiscard]] bool is_answered(std::string_view const call_id) const override {
                return m_session.chat != nullptr && m_session.chat->is_answered(call_id);
            }

            void save() override {
                ai::save_sink_state(m_session);
            }

          protected:
            [[nodiscard]] ai::sink_session& session() noexcept {
                return m_session;
            }

          private:
            ai::sink_session& m_session;
            bridge_io         m_io;
        };

        struct [[nodiscard]] chat_bridge final : session_bridge {
            using session_bridge::session_bridge;

            void append_tool_results(std::vector<ai::tool_result_message> const&) override {
                // The site owns the chat history; tool results travel as text.
            }
        };

        struct [[nodiscard]] api_bridge final : session_bridge {
            using session_bridge::session_bridge;

            void append_tool_results(std::vector<ai::tool_result_message> const& results) override {
                if (session().chat != nullptr) {
                    session().chat->append_tool_results(results);
                }
            }
        };

    } // namespace

    opened_transport::opened_transport(std::unique_ptr<ai::sink_session> session, std::unique_ptr<bridge> operations)
      : m_session(std::move(session)),
        m_ops(std::move(operations)) {}

    ai::sink_session& opened_transport::session() const noexcept {
        return *m_session;
    }

    bridge& opened_transport::operations() const noexcept {
        return *m_ops;
    }

    bridge_mode opened_transport::mode() const noexcept {
        return m_session != nullptr && m_session->instance != nullptr && m_session->instance->info().api
                 ? bridge_mode::api
                 : bridge_mode::chat;
    }

    bool opened_transport::native_tools() const noexcept {
        return m_session != nullptr && m_session->instance != nullptr && m_session->instance->info().native_tools;
    }

    bool opened_transport::owns_history() const noexcept {
        return mode() == bridge_mode::chat;
    }

    ai::provider_info const& opened_transport::provider_info() const {
        return m_session->instance->info();
    }

    ai::conversation& opened_transport::conversation() const {
        return *m_session->chat;
    }

    std::size_t opened_transport::context_tokens() const noexcept {
        return m_session != nullptr ? m_session->options.context_tokens : 0;
    }

    std::string const& opened_transport::model() const noexcept {
        return m_session->options.model;
    }

    std::unique_ptr<bridge> make_bridge(ai::sink_session& session, bridge_io wiring) {
        if (session.instance != nullptr && session.instance->info().api) {
            return std::make_unique<api_bridge>(session, std::move(wiring));
        }
        return std::make_unique<chat_bridge>(session, std::move(wiring));
    }

    std::unique_ptr<opened_transport> make_transport(ai::sink_session session, bridge_io wiring) {
        auto owned_session = std::make_unique<ai::sink_session>(std::move(session));
        auto operations    = make_bridge(*owned_session, std::move(wiring));
        return std::make_unique<opened_transport>(std::move(owned_session), std::move(operations));
    }

} // namespace dana::agents
