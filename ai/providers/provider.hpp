#pragma once

// The provider contract: every adapter opens a conversation whose send()
// yields normalised stream events, so the CLI, renderer and sinks never need
// to know which site is behind them.

#include "../../core/strings.hpp"
#include "../events.hpp"
#include "../session.hpp"
#include "../transcript.hpp"

#include <cstddef>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace dana::ai {

    /**
     * @brief Static description of a provider adapter.
     *
     * Populated once per adapter (see the `info()` override on `provider`) and
     * consumed by the registry, the CLI help output and the session loader to
     * decide how to reach the site, which models to offer and which optional
     * capabilities (API mode, native tools, file upload) are available.
     */
    struct [[nodiscard]] provider_info {
        /// Stable internal identifier used on the command line and in keys/records (e.g. "openai").
        std::string name;

        /// Human-readable display name shown in help and status output.
        std::string label;

        /// Origin (scheme + host) of the site the adapter talks to.
        std::string origin;

        /// Target passed to `session::load` when a signed-in browser session is required.
        std::string session_target;

        /// Model used when neither the caller nor the environment selects one.
        std::string default_model;

        /// Models advertised by the adapter for listing/selection.
        std::vector<std::string> models;

        /// Prompts larger than this many bytes are attached as a file instead of inlined.
        std::size_t inline_limit = 64UL * 1024UL;

        /// True when the adapter cannot work without a loaded browser session.
        bool needs_session = true;

        /// True for HTTP/JSON API providers rather than browser-session web providers.
        bool api = false;

        /// True when the endpoint runs locally (e.g. LM Studio) and needs no remote auth.
        bool local = false;

        /// True when conversations may be persisted to the transcript record store.
        bool recordable = true;

        /// True when the site supports uploading the prompt as a file attachment.
        bool prompt_file_upload = true;

        /// True when oversized prompts should be auto-attached rather than rejected.
        bool auto_attach_by_size = true;

        /// True when the model list must be fetched from the endpoint instead of `models`.
        bool discovers_model = false;

        // The endpoint accepts OpenAI-style `tools` / `tool_choice` and returns
        // native `tool_calls`. The text protocol is the fallback when false.
        /// True when the endpoint supports native OpenAI-style tool calling.
        bool native_tools = false;

        /// True when the endpoint expects the assistant's reasoning to be
        /// replayed as `reasoning_content` on the next request (DeepSeek-style
        /// reasoning models). Off for endpoints that ignore or reject it.
        bool reasoning_replay = false;

        /// Resolved base URL of the endpoint, when known ahead of time.
        std::string base_url;

        /// Environment variable consulted for the base URL.
        std::string base_url_env;

        /// Environment variable consulted for the API key.
        std::string key_env;

        /// Environment variable consulted for the model name.
        std::string model_env;

        /// Fallback base URL used when neither `base_url` nor `base_url_env` yields one.
        std::string default_base_url;
    };

    /**
     * @brief One model entry as reported by an endpoint's model listing.
     */
    struct [[nodiscard]] model_record {
        /// Endpoint-side model identifier passed back in requests.
        std::string id;

        /// Display name for the model.
        std::string name;

        /// Model kind as reported by the endpoint (e.g. "llm", "embedding").
        std::string type;

        /// Availability state as reported by the endpoint (e.g. "loaded").
        std::string state;

        /// Maximum context size in tokens; 0 when the endpoint does not report it.
        std::int64_t context = 0;

        /// Prompt price as an opaque endpoint-formatted string (may be empty).
        std::string prompt_price;

        /// Completion price as an opaque endpoint-formatted string (may be empty).
        std::string completion_price;
    };

    /**
     * @brief Everything needed to open a conversation: prompt preamble, model
     * selection, transport tuning and optional native tool definitions.
     *
     * Constructed by the CLI and handed to `provider::open`; adapters read only
     * the fields relevant to their mode (web session vs. API).
     */
    struct [[nodiscard]] open_options {
        /// System prompt / preamble sent ahead of the first user turn.
        std::string system;

        /// Ordered system parts, concatenated by the adapter into the system
        /// message. When non-empty they take precedence over `system`, letting
        /// the harness send the agent prompt and the instruction files as
        /// separate parts without folding them into the user turn.
        std::vector<std::string> system_parts;

        /// Requested model name; empty lets the provider resolve a default.
        std::string model;

        /// Enables verbose protocol tracing when true.
        bool debug = false;

        /// Per-request timeout in seconds.
        long timeout = 600;

        /// Identifier of the conversation to continue, when resuming.
        std::string conversation_id;

        /// Prior turns as `{role, text}` objects; seeds the resumed transcript.
        nlohmann::json history = nlohmann::json::array();

        /// Durable structured transcript for API providers (assistant
        /// `tool_calls` + `role: tool` results). When present it seeds
        /// `messages()` directly; `history` is then only used by web providers.
        nlohmann::json messages = nlohmann::json::array();

        /// Opaque provider-specific resume state (session tokens, message ids, …).
        nlohmann::json resume = nlohmann::json::object();

        // API providers only.
        /// Base URL override; empty falls back to the provider default.
        std::string base_url;

        /// API key override; empty falls back to the environment/keystore lookup.
        std::string api_key;

        /// Extra endpoint query parameters appended verbatim to the request URL.
        std::vector<std::string> params;

        // Native tool calling (API providers that advertise `native_tools`).
        // Each entry is an OpenAI-style function tool:
        //   {type: "function", function: {name, description, parameters}}
        /// Tool definitions offered to the model; empty disables native tool calling.
        std::vector<nlohmann::json> tools;

        /// Tool-selection policy forwarded to the endpoint; empty leaves the provider default.
        std::string tool_choice; // empty leaves the provider default

        /// Fingerprint of the text tool catalog the resumed session last saw.
        /// The loop uses it to send the catalog once per session and only a
        /// compact update when the catalog actually changes.
        std::string catalog_fingerprint;

        // Context compaction (Phase 7). `context_tokens` is the model's window;
        // 0 lets the conversation use a conservative default. The completion
        // reserve and focal paths feed the same budget.
        std::size_t              context_tokens      = 0;
        std::size_t              reserved_completion = 4096;
        std::vector<std::string> focus;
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

    /**
     * @brief One `role: tool` message fed back to a native provider.
     *
     * Produced by the harness after executing a `native_call` and appended to the
     * transcript via `conversation::append_tool_results`.
     */
    struct [[nodiscard]] tool_result_message {
        /// Identifier of the tool call this message answers; must match `native_call::id`.
        std::string call_id;

        /// Serialised tool output delivered to the model.
        std::string content;
    };

    /**
     * @brief Abstract base class representing an active conversational session.
     *
     * Owns the per-conversation state shared by all adapters: the resolved
     * session match, model name, system prompt, transport settings, the replay
     * history, the opaque resume blob and (for API providers) the structured
     * message transcript and native tool definitions.
     */
    struct [[nodiscard]] conversation {
        /**
         * @brief Builds a conversation from the resolved session and caller options.
         *
         * Moves the session match and the JSON/vector fields out of `options`.
         * When native tools are configured, a durable structured transcript
         * (`options.messages`) seeds `messages()` directly and is repaired for
         * an interrupted turn. When it is absent, the text `history` entries
         * with a non-empty `role` of "user"/"assistant" and non-empty `text`
         * are replayed into the structured transcript (migration from old
         * `{role, text}` records); tool calls from that history are not
         * reconstructed. Web providers keep `messages()` empty and replay
         * `history` instead.
         *
         * @param match   Resolved browser session (cookies, user agent, storage).
         * @param model   Model name selected for this conversation.
         * @param options Caller-supplied options; moved from.
         * @throws nlohmann::json::type_error If a history entry is an object whose
         *         `role` or `text` member is not a string.
         */
        conversation(session::match match, std::string_view const model, open_options options)
          : match_(std::move(match)),
            model_(std::string(model)),
            system_(join_system_parts(options)),
            debug_(options.debug),
            timeout_(options.timeout),
            conversation_id_(std::move(options.conversation_id)),
            history_(std::move(options.history)),
            resume_(std::move(options.resume)),
            tools_(std::move(options.tools)),
            tool_choice_(std::move(options.tool_choice)),
            catalog_fingerprint_(std::move(options.catalog_fingerprint)),
            context_tokens_(options.context_tokens),
            reserved_completion_(options.reserved_completion),
            focus_(std::move(options.focus)) {
            if (!tools_.empty()) {
                if (!options.messages.empty() && transcript::is_structured(options.messages)) {
                    // Durable structured transcript: repair an interrupted turn
                    // so the provider accepts it and the calls are not re-run.
                    messages_ = transcript::repair(std::move(options.messages));
                } else {
                    // Migration: a saved `{role, text}` history seeds the
                    // structured transcript so a resumed native session keeps
                    // its earlier turns.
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
        }

        /// Virtual destructor; adapters may hold background resources.
        virtual ~conversation() = default;

        /**
         * @brief Sends one prompt and streams the normalised response events.
         *
         * Blocks until the response is complete, feeding every event to `sink`.
         * Implementations must also record the turn in `history()` (via `record`)
         * and, in API mode, in `messages()` (via `append_message`).
         *
         * @param prompt User prompt text for this turn.
         * @param files  File tokens/attachments to include with the prompt.
         * @param sink   Callback invoked for each `stream_event`; must not be null.
         * @throws std::runtime_error (or an adapter-specific subclass) on transport,
         *         authentication or protocol failure; adapters may instead report a
         *         fatal condition as an `event_kind::error` event.
         */
        virtual void send(std::string_view prompt, text::string_views files, event_sink const& sink) = 0;

        // Append `role: tool` results for the calls of the previous assistant
        // message. Web providers ignore this; only native API providers use it.
        /**
         * @brief Appends `role: tool` messages answering the previous assistant turn's calls.
         *
         * Default implementation is a no-op, which is correct for web providers
         * that do not support native tool calling.
         *
         * @param results Tool outputs keyed by call id, in emission order.
         */
        virtual void append_tool_results(std::vector<tool_result_message> const& /*results*/) {}

        /**
         * @brief Releases the underlying transport/session resources.
         *
         * Called once when the conversation is no longer needed; the default
         * implementation does nothing.
         */
        virtual void close() {}

        /// @return Identifier used to resume this conversation later; empty if unsupported.
        [[nodiscard]] std::string_view conversation_id() const {
            return conversation_id_;
        }

        /// @return Model name this conversation was opened with.
        [[nodiscard]] std::string_view model() const {
            return model_;
        }

        /// @return Replayable `{role, text}` turns recorded so far.
        [[nodiscard]] nlohmann::json const& history() const {
            return history_;
        }

        /// @return Opaque provider-specific resume state; empty object when none.
        [[nodiscard]] nlohmann::json const& resume() const {
            return resume_;
        }

        /// @return Number of completed turns recorded in this conversation.
        [[nodiscard]] int turns() const {
            return turns_;
        }

        // True when this conversation was opened with native tool definitions.
        /// @return True when `tools()` is non-empty, i.e. native tool calling is enabled.
        [[nodiscard]] bool native_tools() const {
            return !tools_.empty();
        }

        /// @return Native tool definitions offered to the model (empty when disabled).
        [[nodiscard]] std::vector<nlohmann::json> const& tools() const {
            return tools_;
        }

        /// @return Tool-selection policy forwarded to the endpoint; empty means provider default.
        [[nodiscard]] std::string const& tool_choice() const {
            return tool_choice_;
        }

        /// Override the tool-selection policy for the next request. The agent
        /// loop uses `"none"` on its wrap-up step.
        void set_tool_choice(std::string value) {
            tool_choice_ = std::move(value);
        }

        /// @return Fingerprint of the text catalog the session last received.
        [[nodiscard]] std::string const& catalog_fingerprint() const {
            return catalog_fingerprint_;
        }

        /// Remember the catalog fingerprint after a turn sends (or confirms) it.
        void set_catalog_fingerprint(std::string fingerprint) {
            catalog_fingerprint_ = std::move(fingerprint);
        }

        // The in-memory structured transcript (API mode). Empty for text-only
        // conversations, which replay `history_` instead.
        /// @return Structured chat messages for API providers; empty in text-only mode.
        [[nodiscard]] nlohmann::json const& messages() const {
            return messages_;
        }

        /// True when `call_id` already has a `role: tool` result in the
        /// transcript. A resumed turn must not execute such a call again.
        [[nodiscard]] bool is_answered(std::string_view call_id) const {
            if (call_id.empty()) {
                return false;
            }
            for (auto const& message : messages_) {
                if (message.is_object() && message.value("role", "") == "tool" &&
                    message.value("tool_call_id", "") == call_id)
                {
                    return true;
                }
            }
            return false;
        }

        // Compact the structured transcript to the configured context budget.
        // No-op for text-only conversations (they replay `history_`). Called
        // before every send so the request never approaches the window. When
        // `summarize` is set, over-budget units are summarized by it instead of
        // only being dropped.
        void compact_context(std::function<std::string(std::string_view)> summarize = {});

      protected:
        /**
         * @brief Appends a `{role, text}` turn to the replay history.
         *
         * Empty `text` values are ignored so no-op turns never pollute the history.
         *
         * @param role Message role ("user" or "assistant").
         * @param text Message body; ignored when empty.
         */
        void record(std::string_view role, std::string_view text) {
            if (!text.empty()) {
                history_.push_back({
                  {"role", role},
                  {"text", text}
                });
            }
        }

        // Append one structured message. Used by the native API adapters.
        /**
         * @brief Appends one structured chat message to the API transcript.
         *
         * @param message OpenAI-style message object (e.g. `{role, content}` or a
         *        `role: tool` result); moved into `messages()`.
         */
        void append_message(nlohmann::json message) {
            messages_.push_back(std::move(message));
        }

        // Concatenate ordered system parts into the single system message the
        // wire format carries. Falls back to the legacy `system` string.
        static std::string join_system_parts(open_options const& options) {
            if (options.system_parts.empty()) {
                return options.system;
            }
            std::string out;
            for (auto const& part : options.system_parts) {
                if (part.empty()) {
                    continue;
                }
                if (!out.empty()) {
                    out += "\n\n";
                }
                out += part;
            }
            return out.empty() ? options.system : out;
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
        std::string                 catalog_fingerprint_;
        nlohmann::json              messages_            = nlohmann::json::array();
        std::size_t                 context_tokens_      = 0;
        std::size_t                 reserved_completion_ = 4096;
        std::vector<std::string>    focus_;
    };

    /**
     * @brief Abstract interface defining an AI service provider backend.
     *
     * A provider is stateless: it describes itself through `info()`, opens
     * `conversation` objects, and exposes hooks for URL, credential, header and
     * model resolution. The base implementations cover the common OpenAI-style
     * HTTP case; web-session adapters override only what they need.
     */
    struct [[nodiscard]] provider {
        /// Virtual destructor; adapters may hold cached state.
        virtual ~provider() = default;

        /// @return Static description of this adapter (never null, stable for its lifetime).
        [[nodiscard]] virtual provider_info const& info() const = 0;

        /**
         * @brief Opens a new conversation against this provider.
         *
         * @param match   Resolved browser session; may be default-constructed for API providers.
         * @param model   Model name to use; the caller usually pre-resolves it via `resolve_model`.
         * @param options Open options (system prompt, history, resume state, tools, …).
         * @return Owning pointer to the adapter-specific conversation; never null.
         * @throws std::runtime_error (or an adapter-specific subclass) if the
         *         conversation cannot be created.
         */
        virtual std::unique_ptr<conversation>
        open(session::match const& match, std::string_view model, open_options const& options) = 0;

        // API providers override these; the web providers use the defaults.
        /**
         * @brief Resolves the endpoint base URL.
         *
         * @param requested Caller-supplied base URL.
         * @return `requested` unchanged by default; API adapters may substitute a default.
         */
        virtual std::string base_url(std::string_view requested);

        /**
         * @brief Resolves the API key for this provider.
         *
         * Looks the key up through `keys::resolve` using `info().key_env`.
         *
         * @param requested Caller-supplied key, taking precedence over the environment.
         * @return The resolved key, or an empty string when none is configured.
         */
        virtual std::string api_key(std::string_view requested);

        /**
         * @brief Builds the HTTP headers for a request.
         *
         * Default implementation emits `Authorization: Bearer <token>` when a
         * token is available.
         *
         * @param key  Explicit API key; empty triggers `api_key({})` resolution.
         * @param base Base URL, used by adapters that sign per-host; unused by default.
         * @return Header name/value pairs, possibly empty.
         */
        virtual std::vector<std::pair<std::string, std::string>> headers(
          std::string_view key,
          std::string_view base = {});

        /**
         * @brief Builds the chat-completions endpoint URL.
         *
         * @param base Base URL of the endpoint.
         * @return `"<base>/chat/completions"`.
         */
        virtual std::string chat_url(std::string_view base);

        /**
         * @brief Lists the models available on the endpoint.
         *
         * Default implementation returns an empty list (web providers do not
         * discover models).
         *
         * @param base    Base URL of the endpoint.
         * @param timeout Request timeout in seconds.
         * @return Discovered model records, possibly empty.
         */
        virtual std::vector<model_record> chat_models(std::string_view base, long timeout);

        /**
         * @brief Lists endpoint models using an explicit API key.
         *
         * Default implementation ignores `key` and forwards to `chat_models`.
         *
         * @param base    Base URL of the endpoint.
         * @param timeout Request timeout in seconds.
         * @param key     API key to authenticate the listing request.
         * @return Discovered model records, possibly empty.
         */
        virtual std::vector<model_record>
        chat_models_with_key(std::string_view base, long timeout, std::string_view key);

        /**
         * @brief Returns the statically advertised model names.
         *
         * @return `info().models`.
         */
        virtual std::vector<std::string> available_models();

        /**
         * @brief Determines the model name to use for a request.
         *
         * Resolution order: `requested` if non-empty, then the environment
         * variable named by `info().model_env`, then `info().default_model`.
         *
         * @param requested Caller-supplied model name; may be empty.
         * @param base      Base URL, used by adapters that query the endpoint; unused by default.
         * @return The resolved model name; may be empty if nothing is configured.
         */
        virtual std::string resolve_model(std::string_view requested, std::string_view base);

        /**
         * @brief Describes the session this provider needs, for diagnostics.
         *
         * Default implementation returns `{provider, needs_session, session_target}`.
         *
         * @param options Open options; unused by the default implementation.
         * @return JSON object describing the session requirement.
         */
        virtual nlohmann::json session_descriptor(open_options const& options);

        /**
         * @brief Turns a raw error message into an actionable hint.
         *
         * @param message Original error text.
         * @param base    Base URL of the endpoint, for adapter-specific advice; unused by default.
         * @return The message unchanged by default.
         */
        virtual std::string error_hint(std::string_view message, std::string_view base);
    };

} // namespace dana::ai
