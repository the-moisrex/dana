#include "bridge.hpp"

#include <utility>

namespace dana::agents {
    namespace {

        // The shared transport adapter: it turns an `ai::sink_session` plus the
        // loop's output callbacks into the `bridge` interface the agent loop
        // drives. The two concrete subclasses only differ in whether the site or
        // Dana owns the transcript and how tool results are appended.
        struct [[nodiscard]] bridge_base : bridge {
            bridge_base(ai::sink_session session, bridge_config config)
              : m_session(std::move(session)),
                m_config(std::move(config)) {}

            [[nodiscard]] bridge_capabilities capabilities() const noexcept override {
                return {
                  .mode           = mode(),
                  .native_tools   = native_tools(),
                  .owns_history   = owns_history(),
                  .context_tokens = context_tokens(),
                };
            }

            [[nodiscard]] bool native_tools() const noexcept override {
                return m_session.instance != nullptr && m_session.instance->info().native_tools;
            }

            [[nodiscard]] bool owns_history() const noexcept override {
                return mode() == bridge_mode::chat;
            }

            [[nodiscard]] ai::turn_result send(std::string_view prompt) override {
                if (m_session.chat == nullptr || m_session.instance == nullptr) {
                    ai::turn_result failed;
                    failed.status = 1;
                    return failed;
                }
                ai::turn_options options = ai::make_turn_options(m_config.cli, *m_session.chat);
                options.summarize        = m_config.summarize;
                auto const out           = [this](std::string_view const chunk) {
                    if (m_config.out) {
                        m_config.out(chunk);
                    }
                };
                auto const err = [this](std::string_view const chunk) {
                    if (m_config.err) {
                        m_config.err(chunk);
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

            [[nodiscard]] ai::conversation& conversation() override {
                return *m_session.chat;
            }

            [[nodiscard]] ai::sink_session& session() override {
                return m_session;
            }

            [[nodiscard]] std::string const& provider() const noexcept override {
                return m_session.canonical;
            }

            [[nodiscard]] std::string const& model() const noexcept override {
                return m_session.options.model;
            }

            [[nodiscard]] std::size_t context_tokens() const noexcept override {
                return m_session.options.context_tokens;
            }

            [[nodiscard]] std::function<std::string(std::string_view)> summarizer() const override {
                return m_config.summarize;
            }

          private:
            ai::sink_session m_session;
            bridge_config    m_config;
        };

        struct [[nodiscard]] chat_bridge final : bridge_base {
            using bridge_base::bridge_base;

            [[nodiscard]] bridge_mode mode() const noexcept override {
                return bridge_mode::chat;
            }

            void append_tool_results(std::vector<ai::tool_result_message> const&) override {
                // The site owns the chat history; tool results travel as text.
            }
        };

        struct [[nodiscard]] api_bridge final : bridge_base {
            using bridge_base::bridge_base;

            [[nodiscard]] bridge_mode mode() const noexcept override {
                return bridge_mode::api;
            }

            void append_tool_results(std::vector<ai::tool_result_message> const& results) override {
                if (session().chat != nullptr) {
                    session().chat->append_tool_results(results);
                }
            }
        };

    } // namespace

    std::unique_ptr<bridge> make_bridge(ai::sink_session session, bridge_config config) {
        if (session.instance != nullptr && session.instance->info().api) {
            return std::make_unique<api_bridge>(std::move(session), std::move(config));
        }
        return std::make_unique<chat_bridge>(std::move(session), std::move(config));
    }

} // namespace dana::agents
