#pragma once

// The provider contract: every adapter opens a conversation whose send()
// yields normalised stream events, so the CLI, renderer and sinks never need
// to know which site is behind them.

#include "../../core/strings.hpp"
#include "../events.hpp"
#include "../session.hpp"

#include <cstddef>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace dana::ai {

    struct [[nodiscard]] provider_info {
        std::string              name;
        std::string              label;
        std::string              origin;
        std::string              session_target;
        std::string              default_model;
        std::vector<std::string> models;
        std::size_t              inline_limit        = 64UL * 1024UL;
        bool                     needs_session       = true;
        bool                     api                 = false;
        bool                     local               = false;
        bool                     recordable          = true;
        bool                     prompt_file_upload  = true;
        bool                     auto_attach_by_size = true;
        bool                     discovers_model     = false;
        // The endpoint accepts OpenAI-style `tools` / `tool_choice` and returns
        // native `tool_calls`. The text protocol is the fallback when false.
        bool        native_tools                     = false;
        std::string base_url;
        std::string base_url_env;
        std::string key_env;
        std::string model_env;
        std::string default_base_url;
    };

    struct [[nodiscard]] model_record {
        std::string  id;
        std::string  name;
        std::string  type;
        std::string  state;
        std::int64_t context = 0;
        std::string  prompt_price;
        std::string  completion_price;
    };

    struct [[nodiscard]] open_options {
        std::string    system;
        std::string    model;
        bool           debug   = false;
        long           timeout = 600;
        std::string    conversation_id;
        nlohmann::json history = nlohmann::json::array();
        nlohmann::json resume  = nlohmann::json::object();
        // API providers only.
        std::string              base_url;
        std::string              api_key;
        std::vector<std::string> params;
        // Native tool calling (API providers that advertise `native_tools`).
        // Each entry is an OpenAI-style function tool:
        //   {type: "function", function: {name, description, parameters}}
        std::vector<nlohmann::json> tools;
        std::string                 tool_choice; // empty leaves the provider default
    };

    /**
     * @brief Represents a structured native tool call emitted by a model.
     *
     * Encapsulates the unique identifier, function name, and parsed JSON arguments
     * corresponding to a provider-level tool or function call invocation.
     *
     * One tool call the model emitted natively. `arguments` is the parsed JSON object;
     * a malformed argument string is a protocol error, never a call.
     */
    struct [[nodiscard]] native_call {
        /// Unique identifier for the tool call instance (e.g., matching provider response call ID).
        /// todo: use inplace_string<64> for performance?
        std::string id;

        /// Name of the target function or tool to invoke.
        std::string name;

        /// Parsed key-value arguments for the tool invocation, defaulting to an empty JSON object.
        nlohmann::json arguments = nlohmann::json::object();
    };

    // One `role: tool` message fed back to a native provider.
    struct [[nodiscard]] tool_result_message {
        std::string call_id;
        std::string content;
    };

    /**
     * @brief Abstract base class representing an active conversational session.
     */
    struct [[nodiscard]] conversation {
        conversation(session::match match, std::string_view const model, open_options options)
          : match_(std::move(match)),
            model_(std::string(model)),
            system_(options.system),
            debug_(options.debug),
            timeout_(options.timeout),
            conversation_id_(std::move(options.conversation_id)),
            history_(std::move(options.history)),
            resume_(std::move(options.resume)),
            tools_(std::move(options.tools)),
            tool_choice_(std::move(options.tool_choice)) {
            // A resumed text history seeds the structured transcript so a native
            // session does not lose the earlier turns. Tool calls themselves are
            // not reconstructed here (durable migration is a later phase).
            if (!tools_.empty()) {
                for (auto const& entry : history_) {
                    if (!entry.is_object()) {
                        continue;
                    }
                    std::string const role = entry.value("role", "");
                    std::string const text = entry.value("text", "");
                    if ((role == "user" || role == "assistant") && !text.empty()) {
                        messages_.push_back({
                          {   "role", role},
                          {"content", text},
                        });
                    }
                }
            }
        }

        virtual ~conversation() = default;

        virtual void send(std::string_view prompt, text::string_views files, event_sink const& sink) = 0;

        // Append `role: tool` results for the calls of the previous assistant
        // message. Web providers ignore this; only native API providers use it.
        virtual void append_tool_results(std::vector<tool_result_message> const& /*results*/) {}

        virtual void close() {}

        [[nodiscard]] std::string_view conversation_id() const {
            return conversation_id_;
        }

        [[nodiscard]] std::string_view model() const {
            return model_;
        }

        [[nodiscard]] nlohmann::json const& history() const {
            return history_;
        }

        [[nodiscard]] nlohmann::json const& resume() const {
            return resume_;
        }

        [[nodiscard]] int turns() const {
            return turns_;
        }

        // True when this conversation was opened with native tool definitions.
        [[nodiscard]] bool native_tools() const {
            return !tools_.empty();
        }

        [[nodiscard]] std::vector<nlohmann::json> const& tools() const {
            return tools_;
        }

        [[nodiscard]] std::string const& tool_choice() const {
            return tool_choice_;
        }

        // The in-memory structured transcript (API mode). Empty for text-only
        // conversations, which replay `history_` instead.
        [[nodiscard]] nlohmann::json const& messages() const {
            return messages_;
        }

      protected:
        void record(std::string_view role, std::string_view text) {
            if (!text.empty()) {
                history_.push_back({
                  {"role", role},
                  {"text", text}
                });
            }
        }

        // Append one structured message. Used by the native API adapters.
        void append_message(nlohmann::json message) {
            messages_.push_back(std::move(message));
        }

        session::match              match_;
        std::string                 model_;
        std::string                 system_;
        bool                        debug_   = false;
        long                        timeout_ = 600;
        std::string                 conversation_id_;
        nlohmann::json              history_ = nlohmann::json::array();
        nlohmann::json              resume_  = nlohmann::json::object();
        int                         turns_   = 0;
        std::vector<nlohmann::json> tools_;
        std::string                 tool_choice_;
        nlohmann::json              messages_ = nlohmann::json::array();
    };

    /**
     * @brief Abstract interface defining an AI service provider backend.
     */
    struct [[nodiscard]] provider {
        virtual ~provider() = default;

        [[nodiscard]] virtual provider_info const& info() const = 0;
        virtual std::unique_ptr<conversation>
        open(session::match const& match, std::string_view model, open_options const& options) = 0;

        // API providers override these; the web providers use the defaults.
        virtual std::string                                      base_url(std::string_view requested);
        virtual std::string                                      api_key(std::string_view requested);
        virtual std::vector<std::pair<std::string, std::string>> headers(
          std::string_view key,
          std::string_view base = {});
        virtual std::string               chat_url(std::string_view base);
        virtual std::vector<model_record> chat_models(std::string_view base, long timeout);
        virtual std::vector<model_record>
        chat_models_with_key(std::string_view base, long timeout, std::string_view key);
        virtual std::vector<std::string> available_models();
        virtual std::string              resolve_model(std::string_view requested, std::string_view base);
        virtual nlohmann::json           session_descriptor(open_options const& options);
        virtual std::string              error_hint(std::string_view message, std::string_view base);
    };

} // namespace dana::ai
