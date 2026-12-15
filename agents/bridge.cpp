#include "bridge.hpp"

#include <utility>

namespace dana::agents {
    namespace {

        // The shared transport adapter: it turns an `ai::sink_session` plus the
        // loop's output callbacks into the `bridge` interface the agent loop
        // drives. The two concrete subclasses only differ in whether the site or
        // Dana owns the transcript and how tool results are appended.
        struct bridge_base : public bridge {
          public:
            bridge_base(ai::sink_session session, bridge_config config)
              : session_(std::move(session)),
                config_(std::move(config)) {}

            [[nodiscard]] bridge_capabilities capabilities() const noexcept override {
                return {
                  .mode           = mode(),
                  .native_tools   = native_tools(),
                  .owns_history   = owns_history(),
                  .context_tokens = context_tokens(),
                };
            }

            [[nodiscard]] bool native_tools() const noexcept override {
                return session_.instance != nullptr && session_.instance->info().native_tools;
            }

            [[nodiscard]] bool owns_history() const noexcept override {
                return mode() == bridge_mode::chat;
            }

            [[nodiscard]] ai::turn_result send(std::string_view prompt) override {
                if (session_.chat == nullptr || session_.instance == nullptr) {
                    ai::turn_result failed;
                    failed.status = 1;
                    return failed;
                }
                ai::turn_options options = ai::make_turn_options(config_.cli, *session_.chat);
                options.summarize        = config_.summarize;
                auto const out           = [this](std::string_view chunk) {
                    if (config_.out) {
                        config_.out(chunk);
                    }
                };
                auto const err = [this](std::string_view chunk) {
                    if (config_.err) {
                        config_.err(chunk);
                    }
                };
                return ai::run_turn(*session_.chat, *session_.instance, prompt, options, out, err);
            }

            [[nodiscard]] bool is_answered(std::string_view call_id) const override {
                return session_.chat != nullptr && session_.chat->is_answered(call_id);
            }

            void save() override {
                ai::save_sink_state(session_);
            }

            [[nodiscard]] ai::conversation& conversation() override {
                return *session_.chat;
            }

            [[nodiscard]] ai::sink_session& session() override {
                return session_;
            }

            [[nodiscard]] std::string const& provider() const noexcept override {
                return session_.canonical;
            }

            [[nodiscard]] std::string const& model() const noexcept override {
                return session_.options.model;
            }

            [[nodiscard]] std::size_t context_tokens() const noexcept override {
                return session_.options.context_tokens;
            }

            [[nodiscard]] std::function<std::string(std::string_view)> summarizer() const override {
                return config_.summarize;
            }

          protected:
            ai::sink_session session_;
            bridge_config    config_;
        };

        class chat_bridge final : public bridge_base {
          public:
            using bridge_base::bridge_base;

            [[nodiscard]] bridge_mode mode() const noexcept override {
                return bridge_mode::chat;
            }

            void append_tool_results(std::vector<ai::tool_result_message> const&) override {
                // The site owns the chat history; tool results travel as text.
            }
        };

        class api_bridge final : public bridge_base {
          public:
            using bridge_base::bridge_base;

            [[nodiscard]] bridge_mode mode() const noexcept override {
                return bridge_mode::api;
            }

            void append_tool_results(std::vector<ai::tool_result_message> const& results) override {
                if (session_.chat != nullptr) {
                    session_.chat->append_tool_results(results);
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
