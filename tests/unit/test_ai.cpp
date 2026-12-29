// The native AI engine's foundations: prompt-file policy, state records, key
// masking, attachments, the HTTP/SSE transport and the provider registry.

#include "../../ai/conversation_store.hpp"
#include "../../ai/files.hpp"
#include "../../ai/handoff.hpp"
#include "../../ai/history.hpp"
#include "../../ai/http.hpp"
#include "../../ai/keys.hpp"
#include "../../ai/promptfile.hpp"
#include "../../ai/providers/openai_compat.hpp"
#include "../../ai/providers/registry.hpp"
#include "../../ai/render.hpp"
#include "../../ai/state.hpp"
#include "../../core/fs.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <netinet/in.h>
#include <nlohmann/json.hpp>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    void check_equal(std::string_view actual, std::string_view expected, std::string_view what) {
        if (actual != expected) {
            std::cerr << "FAIL: " << what << "\n  expected: " << expected << "\n  actual:   " << actual << '\n';
            ++failures;
        }
    }

    std::filesystem::path temp_dir(std::string_view name) {
        auto            path = std::filesystem::temp_directory_path() /
                               ("prompt-ai-test-" + std::string(name) + "-" + std::to_string(::getpid()));
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directories(path, ec);
        return path;
    }

    void test_promptfile() {
        using namespace dana::ai;
        check_equal(human_size(1), "1 byte", "human_size singular");
        check_equal(human_size(512), "512 bytes", "human_size bytes");
        check_equal(human_size(2048), "2.0 KiB", "human_size KiB");
        check(limit_for(100, std::nullopt) == 100, "limit_for default");
        check(limit_for(100, 5) == 5, "limit_for override");
        check(should_attach("hello world", 10, std::nullopt, std::nullopt), "should_attach above budget");
        check(!should_attach("hi", 10, std::nullopt, std::nullopt), "should_attach below budget");
        check(should_attach("hi", 10, true, std::nullopt), "should_attach forced");
        check(!should_attach("a very long prompt", 10, false, std::nullopt), "should_attach disabled");
        check(!should_attach("", 10, true, std::nullopt), "should_attach empty");

        auto const        path = write_prompt_file("hello\nworld");
        std::ifstream     stream(path);
        std::string const text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
        check_equal(text, "hello\nworld\n", "write_prompt_file adds a newline");
        check(prompt_file_reference(path, 11).contains(path.filename().string()), "reference names the file");
        remove_prompt_file(path);
        check(!std::filesystem::exists(path), "remove_prompt_file");

        check(looks_too_large("HTTP 413: request entity too large"), "looks_too_large 413");
        check(!looks_too_large("connection reset"), "looks_too_large unrelated");
        auto const annotated = annotate_error(
          "HTTP 413: too large",
          "openrouter",
          "OpenRouter",
          "prompt",
          false,
          false,
          false,
          false,
          std::nullopt);
        check(annotated.contains("no upload endpoint"), "annotate_error no-upload remedy");
    }

    void test_history() {
        using namespace dana::ai;
        check_equal(iso_from_epoch(0), "", "epoch zero");
        check_equal(iso_from_epoch(0), "", "epoch zero again");
        check_equal(iso_from_epoch(1'700'000'000), "2023-11-14T22:13:20Z", "iso seconds");
        check_equal(iso_from_epoch(1700000000000.0), "2023-11-14T22:13:20Z", "iso milliseconds");
        check(epoch_of("2023-11-14T22:13:20Z") == 1700000000.0, "epoch round trip");
        check(epoch_of("nonsense") == 0, "epoch nonsense");
    }

    void test_state() {
        using namespace dana::ai;
        auto const dir = temp_dir("state");
        ::setenv("PROMPT_STATE_DIR", dir.string().c_str(), 1);

        state::conversation_record record;
        record.conversation_id = "conv-1";
        record.model           = "model-a";
        record.history         = nlohmann::json::array({
          {{"role", "user"}, {"text", "hi"}},
        });
        record.messages        = nlohmann::json::array({
          {{"role", "user"}, {"content", "hi"}},
          {{"role", "assistant"}, {"content", ""}, {"tool_calls", nlohmann::json::array()}},
        });
        record.resume          = {
          {"cursor", 7},
        };
        record.catalog = "fingerprint-1";
        std::ignore    = state::save("openrouter", record, "scope-test");

        auto const loaded = state::load("openrouter");
        check(loaded.has_value(), "state load");
        check_equal(loaded->conversation_id, "conv-1", "state conversation id");
        check_equal(loaded->model, "model-a", "state model");
        check(loaded->history.is_array() && loaded->history.size() == 1, "state history");
        check(loaded->messages.is_array() && loaded->messages.size() == 2, "state structured messages");
        check_equal(loaded->messages[1].value("role", ""), "assistant", "state message role");
        check_equal(loaded->catalog, "fingerprint-1", "state catalog fingerprint");

        auto const terminal = state::load_terminal("openrouter", "scope-test");
        check(terminal.has_value(), "state terminal mirror");
        check_equal(terminal->conversation_id, "conv-1", "state terminal id");

        // Saving must keep the whole transcript; bounds belong at replay time.
        state::conversation_record long_record;
        long_record.conversation_id = "conv-long";
        long_record.model           = "model-long";
        for (int i = 0; i < 45; ++i) {
            long_record.history.push_back({
              {"role", i % 2 == 0 ? "user" : "assistant"},
              {"text",    "history-" + std::to_string(i)},
            });
        }
        std::ignore            = state::save("openrouter", long_record, "scope-test");
        auto const long_loaded = state::load("openrouter");
        check(long_loaded.has_value(), "long state load");
        check(long_loaded->history.size() == 45, "state keeps full history beyond kMaxHistory");
        check_equal(long_loaded->history.front().value("text", ""), "history-0", "state keeps oldest history entry");

        state::conversation_record long_messages;
        long_messages.conversation_id = "conv-long-messages";
        long_messages.model           = "model-long";
        for (int i = 0; i < 95; ++i) {
            long_messages.messages.push_back({
              {   "role",                         "user"},
              {"content", "message-" + std::to_string(i)},
            });
        }
        std::ignore                = state::save("openrouter", long_messages, "scope-test");
        auto const messages_loaded = state::load("openrouter");
        check(messages_loaded.has_value(), "long messages load");
        check(messages_loaded->messages.size() == 95, "state keeps full messages beyond kMaxMessages");
        check_equal(messages_loaded->messages.back().value("content", ""), "message-94", "state keeps newest message");

        state::clear("openrouter", "scope-test");
        check(!state::load("openrouter").has_value(), "state clear global");
        check(!state::load_terminal("openrouter", "scope-test").has_value(), "state clear terminal");

        std::map<std::string, state::conversation_record> participants;
        participants["openai"] = record;
        state::save_debate({"openai", "openrouter"}, participants, "scope-test");
        auto const debate = state::load_debate({"openrouter", "openai"});
        check(debate.has_value() && debate->size() == 1, "debate state round trip");
        state::clear_debate({"openai", "openrouter"}, "scope-test");
        check(!state::load_debate({"openai", "openrouter"}).has_value(), "debate clear");

        std::filesystem::remove_all(dir);
        ::unsetenv("PROMPT_STATE_DIR");
    }

    // A minimal concrete conversation so the base constructor's transcript
    // seeding and repair can be exercised without a provider.
    struct seed_conversation : dana::ai::conversation {
        using dana::ai::conversation::conversation;

        void send(std::string_view, dana::text::string_views, dana::ai::event_sink const&) override {}
    };

    void test_conversation_seed() {
        using namespace dana::ai;
        session::match const match;
        open_options         opts;
        opts.tools.push_back({
          {    "type",         "function"},
          {"function", {{"name", "read"}}},
        });

        // Migration: a saved text history seeds the structured transcript.
        opts.history = nlohmann::json::array({
          {     {"role", "user"},    {"text", "hi"}},
          {{"role", "assistant"}, {"text", "hello"}},
        });
        seed_conversation const migrated(match, "m", opts);
        check(migrated.messages().size() == 2, "history migrates into the structured transcript");
        check_equal(migrated.messages()[0].value("content", ""), "hi", "migrated user content");

        // A durable structured transcript wins over history, and an interrupted
        // assistant tool_calls message is repaired to an answered call.
        open_options durable;
        durable.tools.push_back({
          {    "type",         "function"},
          {"function", {{"name", "read"}}},
        });
        durable.messages = nlohmann::json::array({
          {{"role", "user"},{"content", "go"}        },
          {
           {"role", "assistant"},
           {"content", ""},{
              "tool_calls",
              nlohmann::json::array({
                {{"id", "call_0"}, {"type", "function"}, {"function", {{"name", "read"}, {"arguments", "{}"}}}},
              }),
            }, },
        });
        durable.history  = nlohmann::json::array({
          {{"role", "user"}, {"text", "ignored"}},
        });
        seed_conversation const resumed(match, "m", durable);
        check(resumed.messages().size() == 3, "durable transcript seeds and repairs");
        check(resumed.is_answered("call_0"), "an interrupted call is marked answered");
        check(!resumed.is_answered("call_1"), "an unknown call is not answered");
    }

    void test_files() {
        using namespace dana::ai;
        check_equal(base64_encode("hello"), "aGVsbG8=", "base64 hello");
        check_equal(base64_encode("a"), "YQ==", "base64 one");
        check_equal(base64_encode("ab"), "YWI=", "base64 two");
        check_equal(dana::fs::guess_mime("x.json"), "application/json", "mime json");
        check_equal(dana::fs::guess_mime("x.png"), "image/png", "mime png");

        auto const dir  = temp_dir("files");
        auto const path = dir / "note.txt";
        {
            std::ofstream stream(path);
            stream << "contents";
        }
        auto const attachment = read_attachment(path.string());
        check_equal(attachment.name, "note.txt", "attachment name");
        check_equal(attachment.data, "contents", "attachment data");
        check_equal(attachment.mime, "text/plain", "attachment mime");
        std::filesystem::remove_all(dir);
    }

    void test_keys() {
        using namespace dana::ai;
        check_equal(keys::mask(""), "", "mask empty");
        check_equal(keys::mask("short"), "*****", "mask short");
        check(keys::mask("sk-or-v1-abcdefghijklmnop").starts_with("sk-or-"), "mask prefix");
        check(keys::mask("sk-or-v1-abcdefghijklmnop").contains("mnop"), "mask suffix");
        check(!keys::mask("sk-or-v1-abcdefghijklmnop").contains("abcdefghijkl"), "mask hides middle");
    }

    void test_transport_helpers() {
        using namespace dana::ai;
        check(normalise_base("localhost:1234") == "http://localhost:1234/v1", "normalise host");
        check(normalise_base("https://openrouter.ai/api/v1/") == "https://openrouter.ai/api/v1", "normalise v1");
        check(normalise_base("http://127.0.0.1:8080") == "http://127.0.0.1:8080/v1", "normalise port");

        auto const params = parse_params({"temperature=0.2", "top_p=1", "stop=null", "label=fast"});
        check(params["temperature"].is_number() && params["temperature"].get<double>() == 0.2, "param number");
        check(params["stop"].is_null(), "param null");
        check(params["label"].is_string() && params["label"].get<std::string>() == "fast", "param string");

        check(is_transient("HTTP 429: too many requests"), "transient 429");
        check(is_transient("curl: (28) timed out"), "transient timeout");
        check(is_transient("HTTP 403: <!DOCTYPE html><title>Just a moment...</title>"),
              "cloudflare challenge is transient");
        check(!is_transient("HTTP 403: forbidden"), "plain 403 is not transient");
        check(!is_transient("HTTP 401: unauthorized"), "not transient 401");
        check(is_network_failure("Failure when receiving data from the peer (HTTP 200)"),
              "libcurl receive error is a network failure");
        check(is_network_failure("websocket receive failed: Server returned nothing (no headers, no data)"),
              "empty websocket reply is a network failure");
        check(is_network_failure("the AvalAI websocket closed before the answer finished"),
              "closed websocket is a network failure");
        check(is_network_failure("the Grok stream stalled"), "stalled stream is a network failure");
        check(is_network_failure("GapGPT websocket dropped before the message was acknowledged"),
              "dropped websocket is a network failure");
        check(is_network_failure("Number of redirects hit maximum amount (HTTP 307)"),
              "redirect loop is a retryable transport failure");

        auto const payloads = sse_payloads({"data: {\"a\":1}", "", ": comment", "event: x", "data:[DONE]"});
        check(payloads.size() == 2, "sse payload count");
        check_equal(payloads[0], "{\"a\":1}", "sse payload 1");
        check_equal(payloads[1], "[DONE]", "sse payload 2");

        std::string content_type;
        auto const  body = encode_multipart(
          {
            {.name = "field", .value = "value",      .filename = "",           .content_type = ""},
            { .name = "file", .value = "bytes", .filename = "a.txt", .content_type = "text/plain"},
        },
          content_type);
        check(content_type.starts_with("multipart/form-data; boundary="), "multipart content type");
        check(body.contains("name=\"field\""), "multipart field");
        check(body.contains("filename=\"a.txt\""), "multipart filename");
        check(body.contains("bytes"), "multipart bytes");
    }

    void test_registry() {
        using namespace dana::ai;
        check(find_provider("lms") != nullptr, "registry lms");
        check(find_provider("openai") != nullptr, "registry openai");
        check(find_provider("openrouter") != nullptr, "registry openrouter");
        check(canonical_provider("lmstudio") == std::optional<std::string>{"lms"}, "alias lmstudio");
        check(canonical_provider("oai") == std::optional<std::string>{"openai"}, "alias oai");
        check(canonical_provider("ai.openrouter") == std::optional<std::string>{"openrouter"}, "alias ai. prefix");
        check(!canonical_provider("nope").has_value(), "unknown provider");
        check(find_provider("openrouter")->info().api, "api flag");
        check(!find_provider("openrouter")->info().needs_session, "no session for api");

        // `chat.<name>` is the browser-session provider; `ai.<name>` is its API
        // variant; a bare name keeps its historical (web) meaning.
        check(canonical_provider("chat.gap") == std::optional<std::string>{"gap"}, "chat. family is the web provider");
        check(canonical_provider("ai.gap") == std::optional<std::string>{"gap-api"}, "ai. family is the API variant");
        check(canonical_provider("gap") == std::optional<std::string>{"gap"}, "bare name stays the web provider");
        check(canonical_provider("chat.claude") == std::optional<std::string>{"claude"}, "chat.claude");
        check(canonical_provider("ai.claude") == std::optional<std::string>{"claude-api"}, "ai.claude");
        check(canonical_provider("ai.lms") == std::optional<std::string>{"lms"}, "api-only provider keeps its name");
        check(find_provider("gap-api") != nullptr, "registry gap-api");
        check(find_provider("gap-api")->info().api, "gap-api is an API provider");
        check(!find_provider("gap-api")->info().needs_session, "gap-api needs no browser session");
        check(find_provider("gap-api")->info().default_base_url == "https://api.gapgpt.ir/v1", "gap-api endpoint");

        check(find_provider("avalai") != nullptr, "registry avalai");
        check(canonical_provider("chat.avalai") == std::optional<std::string>{"avalai"}, "chat.avalai");
        check(canonical_provider("ai.avalai") == std::optional<std::string>{"avalai-api"}, "ai.avalai");
        check(find_provider("avalai")->info().origin == "https://chat.avalai.ir", "avalai origin");
        check(find_provider("avalai")->info().needs_session, "avalai needs a browser session");
        check(!find_provider("avalai")->info().api, "avalai is a web provider");
        check(find_provider("avalai-api") != nullptr, "registry avalai-api");
        check(find_provider("avalai-api")->info().default_base_url == "https://api.avalai.ir/v1",
              "avalai-api endpoint");
        check(!find_provider("avalai-api")->info().needs_session, "avalai-api needs no browser session");
    }

    // A one-shot HTTP server: it answers `body` with `status` and closes.
    class stub_server {
      public:
        explicit stub_server(std::string body, int status = 200, std::string content_type = "text/event-stream")
          : body_(std::move(body)),
            status_(status),
            content_type_(std::move(content_type)),
            socket_(::socket(AF_INET, SOCK_STREAM, 0)) {
            int const one = 1;
            ::setsockopt(socket_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
            sockaddr_in address{};
            address.sin_family      = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            address.sin_port        = 0;
            ::bind(socket_, reinterpret_cast<sockaddr*>(&address), sizeof(address));
            socklen_t length = sizeof(address);
            ::getsockname(socket_, reinterpret_cast<sockaddr*>(&address), &length);
            port_ = ntohs(address.sin_port);
            ::listen(socket_, 4);
            thread_ = std::thread([this] {
                serve();
            });
        }

        ~stub_server() {
            ::shutdown(socket_, SHUT_RDWR);
            ::close(socket_);
            if (thread_.joinable()) {
                thread_.join();
            }
        }

        [[nodiscard]] std::string url() const {
            return "http://127.0.0.1:" + std::to_string(port_);
        }

      private:
        void serve() {
            int const client = ::accept(socket_, nullptr, nullptr);
            if (client < 0) {
                return;
            }
            std::string request;
            char        buffer[4096];
            while (!request.contains("\r\n\r\n")) {
                auto const count = ::read(client, buffer, sizeof(buffer));
                if (count <= 0) {
                    break;
                }
                request.append(buffer, static_cast<std::size_t>(count));
            }
            std::string response =
              "HTTP/1.1 " + std::to_string(status_) + " OK\r\nContent-Type: " + content_type_ +
              "\r\nContent-Length: " + std::to_string(body_.size()) + "\r\nConnection: close\r\n\r\n" + body_;
            ::write(client, response.data(), response.size());
            ::close(client);
        }

        std::string body_;
        int         status_;
        std::string content_type_;
        int         socket_ = -1;
        int         port_   = 0;
        std::thread thread_;
    };

    void test_handoff() {
        using namespace dana::ai;
        using namespace dana::ai::conversation_store;

        // History normalization keeps only user/assistant turns with text.
        auto const history      = nlohmann::json::array({
          {     {"role", "user"},   {"text", "hello"}},
          {   {"role", "system"}, {"text", "ignored"}},
          {{"role", "assistant"},      {"text", "hi"}},
          {{"role", "assistant"},        {"text", ""}},
        });
        auto const from_history = turns_from_history(history);
        check(from_history.size() == 2, "history normalization skips system and empty");
        check(from_history[0].role == "user" && from_history[0].text == "hello", "history user turn");
        check(from_history[1].role == "assistant" && from_history[1].text == "hi", "history assistant turn");

        // Structured transcripts flatten content parts and skip tool messages.
        auto const messages      = nlohmann::json::array({
          {   {"role", "system"},               {"content", "setup"}                                 },
          {     {"role", "user"},
           {"content",
           nlohmann::json::array(
           {{{"type", "text"}, {"text", "part one "}}, {{"type", "text"}, {"text", "part two"}}})}   },
          {{"role", "assistant"},                                                 {"content", "done"}},
          {     {"role", "tool"},                                               {"content", "result"}},
        });
        auto const from_messages = turns_from_messages(messages);
        check(from_messages.size() == 2, "message normalization skips system and tool");
        check_equal(from_messages[0].text, "part one part two", "message content parts flatten");

        // History wins when both are present; messages are the fallback.
        state::conversation_record record;
        record.history  = history;
        record.messages = messages;
        check(turns_from_record(record).size() == 2, "record prefers history");
        record.history = nlohmann::json::array();
        check(turns_from_record(record).size() == 2, "record falls back to messages");

        // `.ai.reply` dedupe rule for the next-step instruction.
        check_equal(handoff::trailing_instruction("answer\nbuild it", "answer"), "build it", "dedupe previous answer");
        check_equal(handoff::trailing_instruction("answer\nbuild it", "answer\n"),
                    "build it",
                    "dedupe trailing newline");
        check_equal(handoff::trailing_instruction("answer", "answer"), "", "dedupe leaves empty");
        check_equal(handoff::trailing_instruction("fresh", "answer"), "fresh", "no prefix keeps text");
        check_equal(handoff::trailing_instruction("answerX", "answer"), "answerX", "partial prefix not stripped");

        // Rendering: header, ordered turns, next step, and whole-turn bounding.
        conversation_store::conversation source;
        source.provider = "gap";
        source.model    = "m1";
        for (int i = 0; i < 6; ++i) {
            source.turns.push_back({.role = "user", .text = "question " + std::to_string(i)});
            source.turns.push_back({.role = "assistant", .text = "answer " + std::to_string(i)});
        }
        auto const full = handoff::render(source, "build it", 64 * 1024);
        check(full.starts_with("# Handoff from gap (m1)"), "render header");
        check(full.find("### User\n\nquestion 0") != std::string::npos, "render first user turn");
        check(full.find("### Assistant\n\nanswer 5") != std::string::npos, "render last assistant turn");
        check(full.ends_with("## Next step\n\nbuild it\n"), "render next step");
        check(full.find("omitted") == std::string::npos, "full render omits nothing");

        auto const bounded = handoff::render(source, "build it", 500);
        check(bounded.size() <= 500, "bounded render respects max bytes");
        check(bounded.starts_with("# Handoff from gap (m1)"), "bounded render keeps header");
        check(bounded.find("question 0") != std::string::npos, "bounded render keeps original task");
        check(bounded.find("answer 5") != std::string::npos, "bounded render keeps recent turn");
        check(bounded.find("omitted") != std::string::npos, "bounded render marks omitted turns");
        check(bounded.ends_with("## Next step\n\nbuild it\n"), "bounded render keeps next step");

        // Chat agent preamble is stripped from the user turns.
        conversation_store::conversation chat;
        chat.provider = "chatgpt";
        chat.turns.push_back({.role = "user",
                              .text = "# Agent\npreamble\n\n# Task\n\nfix the bug\n\nThis session HAS the edit, write "
                                      "and cli tools. Apply it."});
        auto const cleaned = handoff::render(chat, "", 64 * 1024);
        check(cleaned.find("fix the bug") != std::string::npos, "chat render keeps task body");
        check(cleaned.find("preamble") == std::string::npos, "chat render strips agent preamble");
        check(cleaned.find("This session HAS") == std::string::npos, "chat render strips tool note");
        check(cleaned.find("Continue from where the previous conversation stopped.") != std::string::npos,
              "chat render default next step");
    }

    void test_http_retry();

    void test_http_stub() {
        using namespace dana::ai;
        {
            stub_server const server("data: one\n\ndata: two\n\n");
            http_request      request;
            request.url             = server.url() + "/stream";
            request.timeout_seconds = 5;
            std::vector<std::string> lines;
            auto const               response = stream_lines(request, [&lines](std::string_view line) {
                lines.emplace_back(line);
            });
            check(response.status == 200, "stub status");
            check(lines.size() == 4, "stub line count");
            check_equal(lines[0], "data: one", "stub line 1");
        }
        {
            stub_server const server(R"({"error":"boom"})", 401, "application/json");
            http_request      request;
            request.url             = server.url() + "/fail";
            request.timeout_seconds = 5;
            bool threw              = false;
            try {
                (void) perform(request);
            } catch (http_error const& error) {
                threw = true;
                check(error.status() == 401, "http_error status");
                check(error.body().contains("boom"), "http_error body");
            }
            check(threw, "http_error thrown");
        }
        test_http_retry();
    }

    // One reply per connection, in order, so a retry can be observed.
    struct stub_reply {
        int                                              status = 200;
        std::string                                      body;
        std::string                                      content_type = "text/event-stream";
        std::vector<std::pair<std::string, std::string>> headers;
        bool                                             truncate = false; // advertise more bytes than sent, then close
    };

    class sequence_server {
      public:
        explicit sequence_server(std::vector<stub_reply> replies)
          : replies_(std::move(replies)),
            socket_(::socket(AF_INET, SOCK_STREAM, 0)) {
            int const one = 1;
            ::setsockopt(socket_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
            sockaddr_in address{};
            address.sin_family      = AF_INET;
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            address.sin_port        = 0;
            ::bind(socket_, reinterpret_cast<sockaddr*>(&address), sizeof(address));
            socklen_t length = sizeof(address);
            ::getsockname(socket_, reinterpret_cast<sockaddr*>(&address), &length);
            port_ = ntohs(address.sin_port);
            ::listen(socket_, 8);
            thread_ = std::thread([this] {
                serve();
            });
        }

        ~sequence_server() {
            ::shutdown(socket_, SHUT_RDWR);
            ::close(socket_);
            if (thread_.joinable()) {
                thread_.join();
            }
        }

        [[nodiscard]] std::string url() const {
            return "http://127.0.0.1:" + std::to_string(port_);
        }

        [[nodiscard]] int connections() const {
            return connections_.load();
        }

      private:
        void serve() {
            std::size_t index = 0;
            for (;;) {
                int const client = ::accept(socket_, nullptr, nullptr);
                if (client < 0) {
                    return;
                }
                ++connections_;
                std::string request;
                char        buffer[4096];
                while (!request.contains("\r\n\r\n")) {
                    auto const count = ::read(client, buffer, sizeof(buffer));
                    if (count <= 0) {
                        break;
                    }
                    request.append(buffer, static_cast<std::size_t>(count));
                }
                stub_reply reply;
                if (index < replies_.size()) {
                    reply = replies_[index++];
                } else {
                    reply = {
                      .status       = 500,
                      .body         = "exhausted",
                      .content_type = "text/plain",
                      .headers      = {},
                      .truncate     = false,
                    };
                }
                std::string response =
                  "HTTP/1.1 " + std::to_string(reply.status) + " X\r\nContent-Type: " + reply.content_type + "\r\n";
                for (auto const& [name, value] : reply.headers) {
                    response.append(name).append(": ").append(value).append("\r\n");
                }
                std::size_t const length = reply.body.size() + (reply.truncate ? 64 : 0);
                response += "Content-Length: " + std::to_string(length) + "\r\nConnection: close\r\n\r\n";
                response += reply.body;
                ::write(client, response.data(), response.size());
                ::close(client);
            }
        }

        std::vector<stub_reply> replies_;
        int                     socket_ = -1;
        int                     port_   = 0;
        std::atomic<int>        connections_{0};
        std::thread             thread_;
    };

    void test_http_retry() {
        using namespace dana::ai;
        {
            // A transient 503 is retried and the next attempt's body wins.
            sequence_server const server({
              {.status = 503, .body = "busy", .content_type = "text/event-stream", .headers = {}, .truncate = false},
              {
               .status       = 200,
               .body         = "recovered",
               .content_type = "text/event-stream",
               .headers      = {},
               .truncate     = false,
               },
            });
            http_request          request;
            request.url             = server.url() + "/retry";
            request.timeout_seconds = 5;
            request.retries         = 2;
            request.retry_base_ms   = 1;
            request.retry_max_ms    = 2;
            auto const response     = perform(request);
            check_equal(response.body, "recovered", "retry recovers");
            check(server.connections() == 2, "retry made two attempts");
        }
        {
            // Retry-After is honoured (0 keeps the test fast).
            sequence_server const server({
              {
               .status       = 429,
               .body         = "slow down",
               .content_type = "text/event-stream",
               .headers      = {{"Retry-After", "0"}},
               .truncate     = false,
               },
              {.status = 200, .body = "ok", .content_type = "text/event-stream", .headers = {}, .truncate = false},
            });
            http_request          request;
            request.url             = server.url() + "/retry-after";
            request.timeout_seconds = 5;
            request.retries         = 2;
            request.retry_base_ms   = 1;
            request.retry_max_ms    = 2;
            check_equal(perform(request).body, "ok", "retry-after recovers");
            check(server.connections() == 2, "retry-after made two attempts");
        }
        {
            // retry_forever ignores the bounded attempt count: a chat sink must
            // survive more than the default three attempts.
            sequence_server const server({
              {.status = 503, .body = "busy", .content_type = "text/event-stream", .headers = {}, .truncate = false},
              {.status = 503, .body = "busy", .content_type = "text/event-stream", .headers = {}, .truncate = false},
              {
               .status       = 200,
               .body         = "recovered",
               .content_type = "text/event-stream",
               .headers      = {},
               .truncate     = false,
               },
            });
            http_request          request;
            request.url             = server.url() + "/forever";
            request.timeout_seconds = 5;
            request.retries         = 1;
            request.retry_forever   = true;
            request.retry_base_ms   = 1;
            request.retry_max_ms    = 2;
            check_equal(perform(request).body, "recovered", "forever retry recovers");
            check(server.connections() == 3, "forever retry made three attempts");
        }
        {
            // A Cloudflare challenge is a transient edge response, not an auth
            // failure: the same request is retried until it gets through.
            sequence_server const server({
              {
               .status       = 403,
               .body         = "<!DOCTYPE html><title>Just a moment...</title>",
               .content_type = "text/html",
               .headers      = {},
               .truncate     = false,
               },
              {.status = 200, .body = "through", .content_type = "text/event-stream", .headers = {}, .truncate = false},
            });
            http_request          request;
            request.url             = server.url() + "/challenge";
            request.timeout_seconds = 5;
            request.retries         = 1;
            request.retry_forever   = true;
            request.retry_base_ms   = 1;
            request.retry_max_ms    = 2;
            check_equal(perform(request).body, "through", "cloudflare challenge recovers");
            check(server.connections() == 2, "challenge retry made two attempts");
        }
        {
            // A 400 is the site rejecting the request: no retry.
            sequence_server const server({
              {.status = 400, .body = "bad", .content_type = "text/event-stream", .headers = {}, .truncate = false},
              {
               .status       = 200,
               .body         = "unexpected",
               .content_type = "text/event-stream",
               .headers      = {},
               .truncate     = false,
               },
            });
            http_request          request;
            request.url             = server.url() + "/reject";
            request.timeout_seconds = 5;
            request.retries         = 2;
            request.retry_base_ms   = 1;
            request.retry_max_ms    = 2;
            bool threw              = false;
            try {
                (void) perform(request);
            } catch (http_error const& error) {
                threw = true;
                check(error.status() == 400, "400 status");
            }
            check(threw, "400 threw");
            check(server.connections() == 1, "400 not retried");
        }
        {
            // A stream that already delivered a line is never replayed.
            sequence_server const server({
              {
               .status       = 200,
               .body         = "data: one\n\n",
               .content_type = "text/event-stream",
               .headers      = {},
               .truncate     = true,
               },
              {
               .status       = 200,
               .body         = "data: one\n\ndata: two\n\n",
               .content_type = "text/event-stream",
               .headers      = {},
               .truncate     = false,
               },
            });
            http_request          request;
            request.url             = server.url() + "/partial";
            request.timeout_seconds = 5;
            request.retries         = 2;
            request.retry_base_ms   = 1;
            request.retry_max_ms    = 2;
            std::vector<std::string> lines;
            bool                     threw = false;
            try {
                (void) stream_lines(request, [&lines](std::string_view line) {
                    lines.emplace_back(line);
                });
            } catch (http_error const&) {
                threw = true;
            }
            check(threw, "partial stream failed");
            check(lines.size() == 2, "partial stream delivered once");
            check(server.connections() == 1, "partial stream not replayed");
        }
    }

    void test_render() {
        using namespace dana::ai;
        {
            std::string    out;
            std::string    err;
            render_options options;
            options.force_tty = true;
            options.color     = true;
            renderer view(
              options,
              [&out](std::string_view chunk) {
                  out.append(chunk);
              },
              [&err](std::string_view chunk) {
                  err.append(chunk);
              });
            view.handle(thinking("pondering"));
            view.handle(text("**bold** and `code`\n"));
            view.handle(text("plain\n"));
            view.finish();
            check(err.contains("pondering"), "render thinking text");
            check(err.contains("\n\n"), "render thinking separated from answer");
            check(out.contains("\x1b[1m"), "render bold");
            check(out.contains("\x1b[36m"), "render code");
            check(out.contains("\x1b[0m"), "render reset");
            check_equal(view.text(), "**bold** and `code`\nplain\n", "render plain answer");
        }
        {
            std::string    out;
            render_options options;
            options.raw = true;
            renderer view(
              options,
              [&out](std::string_view chunk) {
                  out.append(chunk);
              },
              [](std::string_view) {});
            view.handle(text("**raw**\n"));
            view.finish();
            check_equal(out, "**raw**\n", "render raw passthrough");
        }
        {
            std::string    out;
            render_options options;
            options.force_tty = true;
            options.color     = false;
            renderer view(
              options,
              [&out](std::string_view chunk) {
                  out.append(chunk);
              },
              [](std::string_view) {});
            view.handle(text("# Heading\n"));
            view.finish();
            check_equal(out, "# Heading\n", "render no color");
        }
        {
            std::string    err;
            render_options options;
            options.force_tty = true;
            options.color     = false;
            renderer view(
              options,
              [](std::string_view) {},
              [&err](std::string_view chunk) {
                  err.append(chunk);
              });
            view.handle(usage(nlohmann::json{
              {            "prompt_tokens",                    29'705},
              {        "completion_tokens",                        51},
              {             "total_tokens",                    29'756},
              {"completion_tokens_details", {{"reasoning_tokens", 0}}},
            }));
            view.finish();
            check_equal(err, "[usage] 29.8k tokens (29.7k in · 51 out)\n", "render compact usage");
        }
    }

} // namespace

int main() {
    test_promptfile();
    test_history();
    test_state();
    test_handoff();
    test_conversation_seed();
    test_files();
    test_keys();
    test_transport_helpers();
    test_registry();
    test_render();
    test_http_stub();
    if (failures != 0) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "ai: all checks passed\n";
    return 0;
}
