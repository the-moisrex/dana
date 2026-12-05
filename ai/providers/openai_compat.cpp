#include "openai_compat.hpp"

#include "../diagnostics.hpp"
#include "../files.hpp"
#include "../http.hpp"
#include "../keys.hpp"
#include "../promptfile.hpp"
#include "tool_accumulator.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <map>
#include <nlohmann/json.hpp>
#include <regex>
#include <set>
#include <string>

namespace dana::ai {

    namespace {

        using nlohmann::json;

        constexpr std::size_t kMaxReplay = 40;
        constexpr std::size_t kMaxInline = 16UL * 1024UL * 1024UL;

        /**
         * @brief Retrieves the value of an environment variable.
         *
         * @param name Name of the environment variable to look up.
         * @return std::string The value of the environment variable, or an empty string if unset.
         */
        std::string env_value(std::string_view name) {
            std::string const key(name);
            char const*       raw = std::getenv(key.c_str());
            return raw == nullptr ? std::string{} : std::string(raw);
        }

        /**
         * @brief Converts an ASCII string view to lowercase.
         *
         * @param value Input string view to transform.
         * @return std::string Lowercase copy of the input string.
         */
        std::string lower(std::string_view value) {
            std::string out(value);
            for (char& c : out) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return out;
        }

        /**
         * @brief Trims leading and trailing whitespace characters from a string view.
         *
         * @param value The input string view to trim.
         * @return std::string A trimmed substring, or an empty string if all characters are whitespace.
         */
        std::string trim(std::string_view value) {
            std::size_t const first = value.find_first_not_of(" \t\r\n");
            if (first == std::string_view::npos) {
                return {};
            }
            std::size_t const last = value.find_last_not_of(" \t\r\n");
            return std::string(value.substr(first, last - first + 1));
        }

        /**
         * @brief Checks if a given file name corresponds to a known text-based extension.
         *
         * @param name File name or path to test.
         * @return true If the file matches a recognized text file extension.
         * @return false Otherwise.
         */
        bool is_text_extension(std::string_view name) {
            static std::set<std::string> const extensions{
              ".c",   ".h",     ".hpp", ".cpp",    ".cc",   ".cxx", ".py",    ".sh",   ".bash",  ".md",    ".txt",
              ".rst", ".toml",  ".ini", ".cfg",    ".conf", ".csv", ".tsv",   ".json", ".jsonl", ".yaml",  ".yml",
              ".xml", ".html",  ".css", ".js",     ".ts",   ".tsx", ".jsx",   ".sql",  ".diff",  ".patch", ".log",
              ".env", ".cmake", ".mk",  ".gradle", ".rs",   ".go",  ".java",  ".kt",   ".rb",    ".pl",    ".lua",
              ".php", ".vim",   ".el",  ".fish",   ".zsh",  ".nix", ".proto",
            };
            auto const dot = name.rfind('.');
            if (dot == std::string_view::npos) {
                return false;
            }
            return extensions.contains(lower(name.substr(dot)));
        }

        /**
         * @brief Determines whether a MIME type represents textual data.
         *
         * @param mime MIME type string view (e.g. "application/json", "text/plain").
         * @return true If the MIME type begins with "text/" or matches known text-based application types.
         * @return false Otherwise.
         */
        bool is_text_mime(std::string_view mime) {
            static std::set<std::string> const types{
              "application/json",
              "application/xml",
              "application/yaml",
              "application/x-yaml",
              "application/toml",
              "application/javascript",
              "application/x-sh",
              "application/x-python",
              "application/sql",
              "application/ld+json",
              "image/svg+xml",
            };
            return mime.starts_with("text/") || types.contains(std::string(mime));
        }

        /**
         * @brief Attempts to decode an attachment's payload into UTF-8/plain text.
         *
         * @param value The attachment structure containing binary or text data, MIME type, and filename.
         * @return std::optional<std::string> The string payload if valid non-null text; std::nullopt otherwise.
         */
        std::optional<std::string> as_text(attachment const& value) {
            std::string mime      = value.mime;
            auto const  semicolon = mime.find(';');
            if (semicolon != std::string::npos) {
                mime = mime.substr(0, semicolon);
            }
            mime = lower(trim(mime));
            if (!is_text_mime(mime) && !is_text_extension(value.name)) {
                return std::nullopt;
            }
            if (value.data.contains('\0')) {
                return std::nullopt;
            }
            return value.data;
        }

        /**
         * @brief Extracts a human-readable error description from an API JSON response object.
         *
         * @param error JSON object or scalar returned under the error key.
         * @return std::string Formatted error message.
         */
        std::string error_text(json const& error) {
            if (error.is_object()) {
                if (error.contains("message") && error["message"].is_string()) {
                    return error["message"].get<std::string>();
                }
                if (error.contains("error") && error["error"].is_string()) {
                    return error["error"].get<std::string>();
                }
                return error.dump();
            }
            return error.is_string() ? error.get<std::string>() : error.dump();
        }

        /**
         * @brief Normalizes an OpenAI-compatible API base URL to ensure proper scheme and `/v1` suffix.
         *
         * @param url Raw input endpoint URL.
         * @return std::string Normalized URL including scheme and version path.
         * @throws std::runtime_error If the URL is empty after trimming.
         */
        std::string normalise_base_impl(std::string_view url) {
            std::string text = trim(url);
            while (!text.empty() && text.back() == '/') {
                text.pop_back();
            }
            if (text.empty()) {
                throw std::runtime_error("no API endpoint configured");
            }
            if (!text.contains("://")) {
                text = "http://" + text;
            }
            static std::regex const version(R"(/v\d+$)");
            if (!std::regex_search(text, version)) {
                text += "/v1";
            }
            return text;
        }

        /**
         * @brief Manages a stateful chat conversation with an OpenAI-compatible endpoint.
         */
        struct openai_conversation : conversation {
            /**
             * @brief Constructs an OpenAI conversation session.
             *
             * @param owner Parent provider instance for shared configurations.
             * @param match Matched provider session configuration.
             * @param model Model identifier to use for inference.
             * @param options Connection and session runtime options.
             */
            openai_conversation(provider&              owner,
                                session::match         match,
                                std::string_view const model,
                                open_options const&    options)
              : conversation(std::move(match), model, options),
                owner_(owner),
                base_url_(owner.base_url(options.base_url)),
                api_key_(owner.api_key(options.api_key)),
                params_(parse_params(options.params)) {}

            /**
             * @brief Sends a user prompt along with optional attached files, dispatching stream events.
             *
             * @param prompt Text prompt input from the user.
             * @param files List of file paths to attach to the query.
             * @param sink Callback handler to receive streaming events and errors.
             */
            void send(std::string_view prompt, text::string_views files, event_sink const& sink) override {
                std::vector<attachment> attachments;
                try {
                    for (auto const& path : files) {
                        attachments.push_back(read_attachment(path));
                    }
                } catch (file_error const& failure) {
                    sink(error(failure.what()));
                    return;
                }

                json                     content = json::array();
                std::string              message = std::string(prompt);
                std::vector<std::string> announced;
                bool                     has_parts = false;
                for (auto const& attachment : attachments) {
                    announced.push_back(attachment.name);
                    if (attachment.mime.starts_with("image/")) {
                        has_parts = true;
                        content.push_back({
                          {"type", "image_url"},
                          {
                           "image_url", {{"url", "data:" + attachment.mime + ";base64," + base64_encode(attachment.data)}},
                           },
                        });
                        continue;
                    }
                    auto const text = as_text(attachment);
                    if (!text) {
                        sink(error(attachment.name + ": " + owner_.info().label +
                                   " takes text and image attachments inline; convert it to text, embed it in the "
                                   "chain with `.files`, or mention its path"));
                        return;
                    }
                    if (text->size() > kMaxInline) {
                        sink(error(attachment.name + ": larger than 16 MiB and this provider has no upload endpoint; "
                                                     "split or trim it first"));
                        return;
                    }
                    std::string block = "File: " + attachment.name + "\n```\n" + *text;
                    while (!block.empty() && (block.back() == '\n' || block.back() == '\r')) {
                        block.pop_back();
                    }
                    block += "\n```";
                    if (!message.empty()) {
                        message += "\n\n";
                    }
                    message += block;
                }
                if (has_parts) {
                    content.insert(content.begin(),
                                   {
                                     {"type",  "text"},
                                     {"text", message},
                    });
                } else {
                    content = message;
                }

                for (auto const& name : announced) {
                    sink(tool_call("attach", "done", name));
                }

                bool const native   = native_tools();
                bool const has_user = !prompt.empty() || !attachments.empty();
                json const user_message{
                  {   "role",  "user"},
                  {"content", content},
                };

                json messages = json::array();
                if (native) {
                    // Structured transcript: replay the assistant/tool messages in
                    // order. The new user message is only committed to `messages_`
                    // after the turn succeeds, so a retry cannot duplicate it.
                    if (turns_ == 0 && !system_.empty()) {
                        messages.push_back({
                          {   "role", "system"},
                          {"content",  system_},
                        });
                    }
                    for (auto const& entry : messages_) {
                        messages.push_back(entry);
                    }
                    if (has_user) {
                        messages.push_back(user_message);
                    }
                } else {
                    if (turns_ == 0 && !system_.empty()) {
                        messages.push_back({
                          {   "role", "system"},
                          {"content",  system_},
                        });
                    }
                    std::size_t const start = history_.size() > kMaxReplay ? history_.size() - kMaxReplay : 0;
                    for (std::size_t i = start; i < history_.size(); ++i) {
                        auto const& turn = history_[i];
                        if (!turn.is_object()) {
                            continue;
                        }
                        std::string const role = turn.value("role", "");
                        std::string const text = turn.value("text", "");
                        if ((role == "user" || role == "assistant") && !text.empty()) {
                            messages.push_back({
                              {   "role", role},
                              {"content", text},
                            });
                        }
                    }
                    messages.push_back(user_message);
                }

                json body{
                  {   "model",              model_},
                  {  "stream",                true},
                  {"messages", std::move(messages)},
                };
                if (native) {
                    body["tools"] = tools_;
                    if (!tool_choice_.empty()) {
                        body["tool_choice"] = tool_choice_;
                    }
                }
                for (auto const& [key, value] : params_.items()) {
                    body[key] = value;
                }

                http_request request;
                request.url             = owner_.chat_url(base_url_);
                request.method          = "POST";
                request.json_body       = body.dump(-1, ' ', false, json::error_handler_t::replace);
                request.timeout_seconds = timeout_;
                request.debug           = debug_;
                // A transient network failure must not end the chat. The HTTP
                // layer retries forever until the first byte reaches the caller;
                // after that the CLI continues the partial answer.
                request.retry_forever   = true;
                for (auto const& header : owner_.headers(api_key_)) {
                    request.headers.push_back(header);
                }

                std::string           answer;
                tool_call_accumulator accumulator;
                bool                  terminal  = false;
                bool                  malformed = false;
                try {
                    std::ignore = stream_lines(request, [&](std::string_view line) {
                        if (line.empty() || line.front() == ':') {
                            return;
                        }
                        if (!line.starts_with("data:")) {
                            return;
                        }
                        std::string const payload = trim(line.substr(5));
                        if (payload.empty()) {
                            return;
                        }
                        if (payload == "[DONE]") {
                            terminal = true;
                            return;
                        }
                        json data = json::parse(payload, nullptr, false);
                        if (data.is_discarded() || !data.is_object()) {
                            sink(raw(line));
                            return;
                        }
                        if (data.contains("error") && !data["error"].is_null()) {
                            sink(error(owner_.error_hint(error_text(data["error"]), base_url_)));
                            return;
                        }
                        if (data.contains("choices") && data["choices"].is_array()) {
                            for (auto const& choice : data["choices"]) {
                                if (!choice.is_object()) {
                                    continue;
                                }
                                if (choice.contains("finish_reason") && !choice["finish_reason"].is_null()) {
                                    terminal = true;
                                }
                                if (!choice.contains("delta")) {
                                    continue;
                                }
                                auto const& delta = choice["delta"];
                                std::string reasoning;
                                if (delta.contains("reasoning_content") && delta["reasoning_content"].is_string()) {
                                    reasoning = delta["reasoning_content"].get<std::string>();
                                } else if (delta.contains("reasoning") && delta["reasoning"].is_string()) {
                                    reasoning = delta["reasoning"].get<std::string>();
                                }
                                if (!reasoning.empty()) {
                                    sink(thinking(reasoning));
                                }
                                if (delta.contains("content")) {
                                    auto const& value = delta["content"];
                                    std::string text;
                                    if (value.is_string()) {
                                        text = value.get<std::string>();
                                    } else if (value.is_array()) {
                                        for (auto const& part : value) {
                                            if (part.is_object() && part.contains("text") && part["text"].is_string()) {
                                                text += part["text"].get<std::string>();
                                            }
                                        }
                                    }
                                    if (!text.empty()) {
                                        answer += text;
                                        sink(dana::ai::text(text));
                                    }
                                }
                                if (delta.contains("tool_calls") && delta["tool_calls"].is_array()) {
                                    if (native) {
                                        if (!accumulator.feed(delta["tool_calls"])) {
                                            malformed = true;
                                        }
                                    } else {
                                        for (auto const& call : delta["tool_calls"]) {
                                            if (!call.is_object() || !call.contains("function")) {
                                                continue;
                                            }
                                            auto const&       function = call["function"];
                                            std::string const name     = function.value("name", "");
                                            std::string const args     = function.value("arguments", "");
                                            sink(tool_call(name, "delta", args));
                                        }
                                    }
                                }
                            }
                        }
                        if (data.contains("usage") && data["usage"].is_object() && !data["usage"].empty()) {
                            sink(usage(data["usage"]));
                        }
                    });
                } catch (std::exception const& failure) {
                    sink(error(owner_.error_hint(failure.what(), base_url_)));
                    return;
                }

                if (malformed) {
                    sink(error("malformed native tool call in the stream"));
                    return;
                }
                // Native calls are executable only after a valid terminal signal
                // and complete, parseable arguments. A malformed or incomplete
                // response is a protocol error, never a text-fallback opportunity.
                if (native && !accumulator.empty()) {
                    if (!terminal) {
                        sink(error("native tool calls were incomplete (no terminal signal)"));
                        return;
                    }
                    std::vector<native_call> calls;
                    try {
                        calls = accumulator.finish();
                    } catch (std::exception const& failure) {
                        sink(error(failure.what()));
                        return;
                    }
                    if (has_user) {
                        append_message(user_message);
                    }
                    json tool_calls = json::array();
                    for (auto const& call : calls) {
                        tool_calls.push_back({
                          {      "id",                                                     call.id},
                          {    "type",                                                  "function"},
                          {"function", {{"name", call.name}, {"arguments", call.arguments.dump()}}},
                        });
                    }
                    append_message({
                      {      "role",           "assistant"},
                      {   "content",                answer},
                      {"tool_calls", std::move(tool_calls)},
                    });
                    ++turns_;
                    record("user", prompt);
                    record("assistant", answer);
                    for (auto const& call : calls) {
                        sink(model_tool_call(call.id, call.name, call.arguments.dump()));
                    }
                    sink(done());
                    return;
                }
                if (native) {
                    if (has_user) {
                        append_message(user_message);
                    }
                    append_message({
                      {   "role", "assistant"},
                      {"content",      answer},
                    });
                }
                ++turns_;
                record("user", prompt);
                record("assistant", answer);
                sink(done());
            }

            void append_tool_results(std::vector<tool_result_message> const& results) override {
                for (auto const& result : results) {
                    append_message({
                      {        "role",         "tool"},
                      {"tool_call_id", result.call_id},
                      {     "content", result.content},
                    });
                }
            }

          private:
            provider&   owner_;
            std::string base_url_;
            std::string api_key_;
            json        params_;
        };

    } // namespace
} // namespace dana::ai
