// AvalAI Chat (chat.avalai.ir).
//
// The site's composer talks over an application WebSocket instead of an HTTP
// endpoint.  A browser session supplies the cookies; a short-lived "sesame"
// token (fetched with the session's CSRF cookie) authorises the socket.  Each
// turn is a `MESSAGE_CREATE` frame and the answer arrives as `MESSAGE`/`stream`
// frames carrying content deltas.
//
// Attachments use the site's legacy `/api/files/` flow: ask for an upload
// ticket (MD5 + size), POST the bytes to the returned S3 URL, then reference
// the resulting file id in `requestOptions.fileIds`.  If any step is refused
// (e.g. the account has no upload tier) the turn fails with the server's own
// message instead of silently dropping the attachment.

#include "../diagnostics.hpp"
#include "../files.hpp"
#include "../http.hpp"
#include "../models.hpp"
#include "../uuid.hpp"
#include "../ws.hpp"
#include "provider.hpp"
#include "registry.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <openssl/evp.h>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::ai {

    namespace {

        using nlohmann::json;

        constexpr std::string_view kWsUrl              = "wss://chat.avalai.ir/ws/v2/chat/";
        constexpr std::string_view kOrigin             = "https://chat.avalai.ir";
        constexpr std::string_view kSesame             = "/api/auth/generate-sesame/";
        constexpr std::string_view kCheckId            = "/api/files/check-id/";
        constexpr std::size_t      kTitleLength        = 40;
        constexpr std::size_t      kErrorTextLimit     = 300;
        constexpr std::size_t      kInlineLimit        = 64UL * 1024UL;
        constexpr std::int64_t     kMaxStreamWait      = 600;
        constexpr std::int64_t     kUploadTimeout      = 300;
        constexpr std::int64_t     kSesameTimeout      = 30;
        constexpr int              kTurnRetries        = 2;
        constexpr std::int64_t     kHttpOkMin          = 200;
        constexpr std::int64_t     kHttpOkMax          = 300;
        constexpr std::size_t      kMaxEntityLength    = 8;
        constexpr unsigned         kNibbleMask         = 0xFU;
        constexpr double           kDefaultTemperature = 0.7;

        constexpr unsigned char kUtf8ContinuationMask = 0xC0U;
        constexpr unsigned char kUtf8Continuation     = 0x80U;

        constexpr std::array<char, 16>
          kHexLower{'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
        constexpr std::array<char, 16>
          kHexUpper{'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'A', 'B', 'C', 'D', 'E', 'F'};

        char hex_digit(unsigned value) {
            return kHexLower.at(static_cast<std::size_t>(value & kNibbleMask));
        }

        char hex_digit_upper(unsigned value) {
            return kHexUpper.at(static_cast<std::size_t>(value & kNibbleMask));
        }

        std::string head_codepoints(std::string_view text, std::size_t limit) {
            std::size_t count = 0;
            for (char const byte : text) {
                if ((static_cast<unsigned char>(byte) & kUtf8ContinuationMask) != kUtf8Continuation) {
                    ++count;
                }
            }
            if (count <= limit) {
                return std::string(text);
            }
            std::size_t index = 0;
            std::size_t seen  = 0;
            while (index < text.size() && seen < limit) {
                ++index;
                while (index < text.size() && (static_cast<unsigned char>(text.substr(index, 1).front()) &
                                               kUtf8ContinuationMask) == kUtf8Continuation)
                {
                    ++index;
                }
                ++seen;
            }
            return std::string(text.substr(0, index));
        }

        // Percent-encode like JavaScript's encodeURIComponent.
        std::string url_encode(std::string_view value) {
            std::string out;
            out.reserve(value.size());
            for (char const character : value) {
                auto const byte = static_cast<unsigned char>(character);
                if ((byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') || (byte >= '0' && byte <= '9') ||
                    character == '-' || character == '_' || character == '.' || character == '!' || character == '~' ||
                    character == '*' || character == '\'' || character == '(' || character == ')')
                {
                    out += character;
                } else {
                    out += '%';
                    out += hex_digit_upper(static_cast<unsigned>(byte) >> 4U);
                    out += hex_digit_upper(static_cast<unsigned>(byte));
                }
            }
            return out;
        }

        std::string strip_html(std::string_view html) {
            std::string out;
            out.reserve(html.size());
            bool in_tag = false;
            for (std::size_t i = 0; i < html.size(); ++i) {
                char const character = html.at(i);
                if (character == '<') {
                    in_tag = true;
                    continue;
                }
                if (character == '>') {
                    in_tag = false;
                    continue;
                }
                if (in_tag) {
                    continue;
                }
                if (character == '&') {
                    auto const semi = html.find(';', i + 1);
                    if (semi != std::string_view::npos && semi - i <= kMaxEntityLength) {
                        std::string_view const entity = html.substr(i + 1, semi - i - 1);
                        if (entity == "nbsp") {
                            out += ' ';
                        } else if (entity == "amp") {
                            out += '&';
                        } else if (entity == "lt") {
                            out += '<';
                        } else if (entity == "gt") {
                            out += '>';
                        } else if (entity == "quot") {
                            out += '"';
                        } else if (entity == "#39" || entity == "apos") {
                            out += '\'';
                        } else {
                            out += html.substr(i, semi - i + 1);
                        }
                        i = semi;
                        continue;
                    }
                }
                out += character;
            }
            return out;
        }

        json object_or(json const& value, std::string_view key) {
            if (!value.is_object() || !value.contains(key)) {
                return json::object();
            }
            auto const& found = value.at(std::string(key));
            return found.is_object() ? found : json::object();
        }

        // The site sends explicit nulls for fields that do not apply to a frame
        // (e.g. `content` on a status update), and nlohmann's `.value()` throws
        // when the stored value is null.  These helpers treat null/wrong-typed
        // fields as absent instead.
        std::string string_field(json const& value, std::string_view key, std::string_view fallback = {}) {
            if (!value.is_object() || !value.contains(key)) {
                return std::string(fallback);
            }
            auto const& found = value.at(std::string(key));
            return found.is_string() ? found.get<std::string>() : std::string(fallback);
        }

        bool bool_field(json const& value, std::string_view key, bool fallback = false) {
            if (!value.is_object() || !value.contains(key)) {
                return fallback;
            }
            auto const& found = value.at(std::string(key));
            return found.is_boolean() ? found.get<bool>() : fallback;
        }

        int int_field(json const& value, std::string_view key, int fallback = 0) {
            if (!value.is_object() || !value.contains(key)) {
                return fallback;
            }
            auto const& found = value.at(std::string(key));
            return found.is_number_integer() ? found.get<int>() : fallback;
        }

        std::string error_text(json const& frame) {
            json const payload = object_or(frame, "payload");
            if (payload.contains("message")) {
                auto const& message = payload.at("message");
                if (message.is_string() && !message.get<std::string>().empty()) {
                    return head_codepoints(message.get<std::string>(), kErrorTextLimit);
                }
                if (message.is_object() && !message.empty()) {
                    return head_codepoints(message.dump(), kErrorTextLimit);
                }
            }
            return head_codepoints(frame.dump(), kErrorTextLimit);
        }

        std::int64_t epoch_ms() {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::system_clock::now().time_since_epoch())
              .count();
        }

        std::string md5_hex(std::string_view data) {
            std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
            unsigned int                               length = 0;
            EVP_MD_CTX*                                ctx    = EVP_MD_CTX_new();
            if (ctx == nullptr) {
                throw std::runtime_error("could not initialise MD5");
            }
            bool const computed =
              EVP_DigestInit_ex(ctx, EVP_md5(), nullptr) == 1 && EVP_DigestUpdate(ctx, data.data(), data.size()) == 1 &&
              EVP_DigestFinal_ex(ctx, digest.data(), &length) == 1;
            EVP_MD_CTX_free(ctx);
            if (!computed) {
                throw std::runtime_error("could not compute the file checksum");
            }
            std::string out;
            out.reserve(static_cast<std::size_t>(length) * 2U);
            for (unsigned int i = 0; i < length; ++i) {
                auto const value  = static_cast<unsigned>(digest.at(i));
                out              += hex_digit(value >> 4U);
                out              += hex_digit(value);
            }
            return out;
        }

        std::string csrf_token(session::match const& match) {
            auto const token = session::cookie_value(match, "csrftoken");
            if (!token || token->empty()) {
                throw std::runtime_error("no csrftoken cookie; sign in to chat.avalai.ir again");
            }
            return *token;
        }

        std::string fetch_sesame(session::match const& match, std::int64_t timeout) {
            http_request request;
            request.url             = std::string(kOrigin) + std::string(kSesame);
            request.method          = "GET";
            request.timeout_seconds = std::min<std::int64_t>(timeout, kSesameTimeout);
            request.retries         = 1;
            request.headers         = session::build_headers(
              match,
              {
                {      "Accept",         "application/json"},
                {     "Referer", std::string(kOrigin) + "/"},
                {      "Origin",       std::string(kOrigin)},
                {"Content-Type",         "application/json"},
                { "X-CSRFToken",          csrf_token(match)},
            });
            json const  data = request_json(request);
            std::string sesame;
            if (data.is_object()) {
                sesame = string_field(data, "sesame");
                if (sesame.empty() && data.contains("data") && data.at("data").is_object()) {
                    sesame = string_field(data.at("data"), "sesame");
                }
            }
            if (sesame.empty()) {
                throw std::runtime_error(
                  "the sesame endpoint returned no token: " + head_codepoints(data.dump(), kErrorTextLimit));
            }
            return sesame;
        }

        struct [[nodiscard]] uploaded_file {
            std::string id;
            std::string name;
        };

        uploaded_file upload_file(session::match const& match, attachment const& file) {
            std::string const mime = file.mime.empty() ? guess_mime(file.name) : file.mime;

            json const ticket_request{
              {    "file_name",          file.name},
              {    "file_type",               mime},
              {"file_checksum", md5_hex(file.data)},
              {    "file_size",   file.data.size()},
            };

            http_request request;
            request.url             = std::string(kOrigin) + std::string(kCheckId);
            request.method          = "POST";
            request.json_body       = ticket_request.dump(-1, ' ', false, json::error_handler_t::replace);
            request.timeout_seconds = kSesameTimeout;
            request.headers         = session::build_headers(
              match,
              {
                {     "Accept",         "application/json"},
                {    "Referer", std::string(kOrigin) + "/"},
                {     "Origin",       std::string(kOrigin)},
                {"X-CSRFToken",          csrf_token(match)},
            });

            json const ticket = request_json(request);
            if (!ticket.is_object()) {
                throw std::runtime_error("upload failed: " + head_codepoints(ticket.dump(), kErrorTextLimit));
            }
            std::string const file_id = string_field(ticket, "file_id");
            if (file_id.empty()) {
                throw std::runtime_error("upload failed: " + head_codepoints(ticket.dump(), kErrorTextLimit));
            }
            if (!bool_field(ticket, "requires_upload", true)) {
                return {.id = file_id, .name = file.name};
            }

            std::string const upload_url = string_field(ticket, "upload_url");
            if (upload_url.empty()) {
                throw std::runtime_error("upload failed: the ticket has no upload_url");
            }
            if (!ticket.contains("upload_fields") || !ticket.at("upload_fields").is_object()) {
                throw std::runtime_error("upload failed: the ticket has no upload_fields");
            }

            std::vector<multipart_field> fields;
            for (auto const& [key, value] : ticket.at("upload_fields").items()) {
                fields.push_back({
                  .name         = key,
                  .value        = value.is_string() ? value.get<std::string>() : value.dump(),
                  .filename     = "",
                  .content_type = "",
                });
            }
            fields.push_back({
              .name         = "file",
              .value        = file.data,
              .filename     = file.name,
              .content_type = mime,
            });

            std::string       content_type;
            std::string const body = encode_multipart(fields, content_type);

            http_request upload;
            upload.url             = upload_url;
            upload.method          = "POST";
            upload.body            = body;
            upload.content_type    = content_type;
            upload.timeout_seconds = kUploadTimeout;
            upload.impersonate     = "firefox";

            auto const [status, response] = request_raw(upload);
            if (status < kHttpOkMin || status >= kHttpOkMax) {
                throw std::runtime_error(
                  "S3 upload failed (" + std::to_string(status) + "): " + head_codepoints(response, kErrorTextLimit));
            }
            return {.id = file_id, .name = file.name};
        }

        class avalai_provider : public provider {
          public:
            avalai_provider()
              : info_{
                  .name                = "avalai",
                  .label               = "AvalAI Chat",
                  .origin              = std::string(kOrigin),
                  .session_target      = "chat.avalai.ir",
                  .default_model       = std::string(models::default_model("avalai")),
                  .models              = models::list("avalai"),
                  .inline_limit        = kInlineLimit,
                  .needs_session       = true,
                  .api                 = false,
                  .local               = false,
                  .recordable          = true,
                  .prompt_file_upload  = true,
                  .auto_attach_by_size = true,
                  .discovers_model     = false,
                  .base_url            = "",
                  .base_url_env        = "",
                  .key_env             = "",
                  .model_env           = "",
                  .default_base_url    = "",
                } {}

            [[nodiscard]] provider_info const& info() const override {
                return info_;
            }

            std::unique_ptr<conversation>
            open(session::match const& match, std::string_view model, open_options const& options) override;

            [[nodiscard]] std::string resolve_model(std::string_view requested, std::string_view /*base*/) override {
                if (requested.empty()) {
                    return info_.default_model;
                }
                if (auto const alias = models::resolve_alias("avalai", requested)) {
                    return alias->empty() ? info_.default_model : std::string(*alias);
                }
                return std::string(requested);
            }

          private:
            provider_info info_;
        };

        class avalai_conversation : public conversation {
          public:
            avalai_conversation(avalai_provider&    owner,
                                session::match      match,
                                std::string_view    model,
                                open_options const& options)
              : conversation(std::move(match), model, options),
                owner_(&owner),
                new_conversation_(conversation_id_.empty()) {
                if (model_.empty()) {
                    model_ = owner_->info().default_model;
                }
            }

            void send(std::string_view prompt, text::string_views files, event_sink const& sink) override {
                if (match_.cookie_header.empty()) {
                    sink(error("no cookies in the AvalAI session; log in to chat.avalai.ir"));
                    return;
                }

                std::vector<attachment> attachments;
                try {
                    attachments = read_attachments(files);
                } catch (file_error const& failure) {
                    sink(error(failure.what()));
                    return;
                }

                json request_options = json::object();
                if (!attachments.empty()) {
                    json file_ids   = json::array();
                    json file_names = json::array();
                    for (auto const& file : attachments) {
                        uploaded_file uploaded;
                        try {
                            uploaded = upload_file(match_, file);
                        } catch (std::exception const& failure) {
                            sink(error("chat.avalai: " + std::string(failure.what())));
                            return;
                        }
                        file_ids.push_back(uploaded.id);
                        file_names.push_back(uploaded.name);
                        sink(tool_call("upload", "done", file.name));
                    }
                    request_options = json{
                      {      "fileIds",   file_ids},
                      {    "fileNames", file_names},
                      { "userLanguage",       "en"},
                      {  "privateMode",      false},
                      {"reasoningMode",      false},
                    };
                }

                std::string answer;
                for (int attempt = 0;; ++attempt) {
                    bool       emitted_text = false;
                    bool       sent         = false;
                    auto const tracking     = [&emitted_text, &sink](stream_event const& event) {
                        if (event.kind == event_kind::text) {
                            emitted_text = true;
                        }
                        sink(event);
                    };
                    try {
                        ensure_socket();
                        send_turn(prompt, request_options);
                        sent = true;
                        read(tracking, answer);
                        break;
                    } catch (std::exception const& failure) {
                        close();
                        if (sent || emitted_text || attempt + 1 >= kTurnRetries || !is_network_failure(failure.what()))
                        {
                            sink(error("AvalAI stream failed: " + std::string(failure.what())));
                            return;
                        }
                        warn("AvalAI connection dropped (" + std::string(failure.what()) + "); retrying", "ai");
                    }
                }

                ++turns_;
                record("user", prompt);
                record("assistant", answer);
            }

            void close() override {
                socket_.close();
            }

          private:
            void ensure_socket() {
                if (socket_.connected()) {
                    return;
                }
                socket_.set_debug(debug_);
                std::string const sesame = fetch_sesame(match_, timeout_);
                std::string       url(kWsUrl);
                url += "?sesame=";
                url += url_encode(sesame);

                std::vector<std::pair<std::string, std::string>> headers;
                if (!match_.user_agent.empty()) {
                    headers.emplace_back("User-Agent", match_.user_agent);
                }
                if (!match_.cookie_header.empty()) {
                    headers.emplace_back("Cookie", match_.cookie_header);
                }
                headers.emplace_back("Referer", std::string(kOrigin) + "/");
                socket_.connect(url, headers, kOrigin, timeout_);
            }

            void send(json const& payload) {
                socket_.send_text(payload.dump(-1, ' ', false, json::error_handler_t::replace));
            }

            void send_turn(std::string_view prompt, json const& request_options) {
                if (conversation_id_.empty()) {
                    conversation_id_ = uuid4();
                }
                if (new_conversation_) {
                    json payload{
                      {"id", conversation_id_},
                      {"title", head_codepoints(prompt, kTitleLength)},
                      {"category", "personal"},
                      {"favorite", false},
                      {"tone", ""},
                      {"personality", ""},
                      {"temperature", kDefaultTemperature},
                    };
                    if (!system_.empty()) {
                        payload.emplace("system_message", system_);
                    }
                    send(json{
                      {   "type", "CONVERSATION_MODIFIED"},
                      {"payload",                 payload},
                    });
                    new_conversation_ = false;
                }

                json const message{
                  {            "id",             uuid4()},
                  {"conversationId",    conversation_id_},
                  {          "text", std::string(prompt)},
                  {          "role",              "user"},
                  {         "model",              model_},
                  {"requestOptions",     request_options},
                  {   "requestedAt",          epoch_ms()},
                };
                pending_message_id_ = message.at("id").get<std::string>();
                send(json{
                  {   "type", "MESSAGE_CREATE"},
                  {"payload",          message},
                });
            }

            void read(event_sink const& sink, std::string& answer) {
                auto const  deadline = std::chrono::steady_clock::now() +
                                       std::chrono::seconds(std::min<std::int64_t>(timeout_, kMaxStreamWait));
                std::string last_reasoning;
                std::string last_thinking;
                int         last_chunk = -2;

                for (;;) {
                    auto const left =
                      std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now())
                        .count();
                    if (left <= 0) {
                        throw ws_error("timed out waiting for the AvalAI stream");
                    }
                    auto message = socket_.receive(static_cast<int>(left));
                    if (!message) {
                        continue;
                    }
                    if (message->close) {
                        throw ws_error("the AvalAI websocket closed before the answer finished");
                    }

                    json const frame = json::parse(message->data, nullptr, false);
                    if (frame.is_discarded() || !frame.is_object()) {
                        sink(raw(message->data));
                        continue;
                    }

                    // The delivery ack has no `type`: its id is
                    // `<messageId>_<requestedAt>` and it carries a status.
                    if (!frame.contains("type") && frame.contains("status")) {
                        std::string const ack_id = string_field(frame, "id");
                        if (pending_message_id_.empty() || ack_id.starts_with(pending_message_id_)) {
                            if (string_field(frame, "status") != "success") {
                                std::string reason = "message delivery failed";
                                if (frame.contains("error")) {
                                    auto const& raw_error = frame.at("error");
                                    reason = raw_error.is_string() ? raw_error.get<std::string>() : raw_error.dump();
                                }
                                throw std::runtime_error(head_codepoints(reason, kErrorTextLimit));
                            }
                            continue;
                        }
                    }

                    std::string const type = string_field(frame, "type");
                    if (type == "ERROR") {
                        sink(error(error_text(frame)));
                        return;
                    }
                    if (type == "WARNING") {
                        warn(error_text(frame), "ai");
                        continue;
                    }
                    if (type != "MESSAGE") {
                        continue;
                    }

                    json const        payload = object_or(frame, "payload");
                    std::string const action  = string_field(payload, "action");
                    json const        item    = object_or(payload, "message");
                    if (!item.is_object() || item.empty()) {
                        continue;
                    }
                    std::string const conversation_key = string_field(item, "conversation_id");
                    if (!conversation_key.empty() && conversation_key != conversation_id_) {
                        continue;
                    }
                    if (string_field(item, "role") != "assistant") {
                        continue;
                    }

                    std::string const status = string_field(item, "status");
                    if (status == "failed") {
                        sink(error("the model failed to answer"));
                        return;
                    }

                    std::string const reasoning = string_field(item, "reasoning_steps");
                    if (!reasoning.empty()) {
                        std::string const plain = strip_html(reasoning);
                        if (plain.size() > last_reasoning.size() && plain.starts_with(last_reasoning)) {
                            sink(thinking(plain.substr(last_reasoning.size())));
                        }
                        last_reasoning = plain;
                    }

                    int const chunk_index = int_field(item, "chunk_index", 0);
                    if (chunk_index == -1) {
                        std::string const thinking_message = strip_html(string_field(item, "thinking_message"));
                        if (!thinking_message.empty() && thinking_message != last_thinking) {
                            sink(thinking(thinking_message + "\n"));
                            last_thinking = thinking_message;
                        }
                        continue;
                    }

                    std::string const content = string_field(item, "content");
                    bool const        final   = bool_field(item, "is_final", false);
                    if (!final) {
                        if (action == "stream" && chunk_index > last_chunk && !content.empty()) {
                            sink(text(content));
                            answer     += content;
                            last_chunk  = chunk_index;
                        }
                        continue;
                    }

                    if (answer.empty()) {
                        if (!content.empty()) {
                            sink(text(content));
                            answer = content;
                        }
                    } else if (content.size() > answer.size() && content.starts_with(answer)) {
                        sink(text(content.substr(answer.size())));
                        answer = content;
                    }
                    sink(done());
                    return;
                }
            }

            avalai_provider* owner_;
            websocket        socket_;
            std::string      pending_message_id_;
            bool             new_conversation_ = true;
        };

        std::unique_ptr<conversation>
        avalai_provider::open(session::match const& match, std::string_view model, open_options const& options) {
            return std::make_unique<avalai_conversation>(*this, match, model, options);
        }

    } // namespace

} // namespace dana::ai

[[maybe_unused]] bool const avalai_registered =
  dana::ai::register_provider(std::make_unique<dana::ai::avalai_provider>());
