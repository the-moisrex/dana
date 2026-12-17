// Bridge seam: chat/API mode selection, metadata derived from the session, and
// explicit append_tool_results dispatch.

#include "../../agents/bridge.hpp"

#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

    constexpr std::size_t kTestContextTokens = 4096;

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    struct fake_conversation : dana::ai::conversation {
        fake_conversation()
          : dana::ai::conversation(dana::ai::session::match{}, "test-model", dana::ai::open_options{}) {}

        void send(std::string_view prompt, dana::text::string_views, dana::ai::event_sink const& sink) override {
            last_prompt = std::string(prompt);
            sink(dana::ai::thinking("pondering"));
            sink(dana::ai::text("ok"));
            sink(dana::ai::done());
        }

        void append_tool_results(std::vector<dana::ai::tool_result_message> const& results) override {
            appended += results.size();
        }

        std::string last_prompt;
        std::size_t appended = 0;
    };

    struct context_limit_conversation final : fake_conversation {
        void send(std::string_view, dana::text::string_views, dana::ai::event_sink const& sink) override {
            sink(dana::ai::text("partial answer"));
            sink(dana::ai::error("context length exceeded", dana::ai::turn_failure::context_limit));
        }
    };

    struct fake_provider final : dana::ai::provider {
        explicit fake_provider(dana::ai::provider_info value) : description(std::move(value)) {}

        [[nodiscard]] dana::ai::provider_info const& info() const override {
            return description;
        }

        std::unique_ptr<dana::ai::conversation>
        open(dana::ai::session::match const&, std::string_view, dana::ai::open_options const&) override {
            return nullptr;
        }

        dana::ai::provider_info description;
    };

    struct fixture {
        explicit fixture(dana::ai::provider_info info) : provider(std::move(info)) {}

        dana::ai::sink_session make_session() {
            auto chat = std::make_unique<fake_conversation>();
            chat_ptr  = chat.get();
            dana::ai::sink_session session;
            session.label                  = provider.description.name;
            session.canonical              = provider.description.name;
            session.instance               = &provider;
            session.chat                   = std::move(chat);
            session.options.model          = "test-model";
            session.options.context_tokens = kTestContextTokens;
            return session;
        }

        fake_provider      provider;
        fake_conversation* chat_ptr = nullptr;
    };

    void test_chat_bridge() {
        dana::ai::provider_info info;
        info.name         = "chat";
        info.api          = false;
        info.native_tools = false;
        fixture                 env(std::move(info));
        std::string             thoughts;
        dana::agents::bridge_io wiring;
        wiring.on_event = [&thoughts](dana::ai::stream_event const& event) {
            if (event.kind == dana::ai::event_kind::thinking) {
                thoughts += event.text;
            }
        };
        auto transport = dana::agents::make_transport(env.make_session(), std::move(wiring));
        check(transport->mode() == dana::agents::bridge_mode::chat, "chat: mode");
        check(!transport->native_tools(), "chat: no native tools");
        check(transport->owns_history(), "chat: owns site history");
        check(transport->model() == "test-model", "chat: model from session options");
        check(transport->context_tokens() == kTestContextTokens, "chat: context budget from session options");

        auto const result = transport->operations().send("hello", {});
        check(result.status == 0, "chat: send succeeds");
        check(result.answer == "ok", "chat: answer returned");
        check(thoughts == "pondering", "chat: thinking events forwarded to the bridge observer");
        check(env.chat_ptr->last_prompt == "hello", "chat: prompt forwarded to conversation");
        transport->operations().append_tool_results({
          {.call_id = "id", .content = "content"},
        });
        check(env.chat_ptr->appended == 0, "chat: append_tool_results is a no-op");
    }

    void test_api_bridge() {
        dana::ai::provider_info info;
        info.name         = "api";
        info.api          = true;
        info.native_tools = true;
        fixture env(std::move(info));
        auto    transport = dana::agents::make_transport(env.make_session(), {});
        check(transport->mode() == dana::agents::bridge_mode::api, "api: mode");
        check(transport->native_tools(), "api: native tools");
        check(!transport->owns_history(), "api: Dana owns history");
        transport->operations().append_tool_results({
          {.call_id = "id", .content = "content"},
        });
        check(env.chat_ptr->appended == 1, "api: append_tool_results forwards");
    }

    void test_context_limit_classification() {
        dana::ai::provider_info info;
        info.name = "api";
        info.api  = true;
        fake_provider const        provider(std::move(info));
        context_limit_conversation chat;
        dana::ai::turn_options     options;
        options.no_color  = true;
        auto const out    = [](std::string_view) {};
        auto const err    = [](std::string_view) {};
        auto const result = dana::ai::run_turn(chat, provider, "hello", options, out, err);
        check(result.status == 1, "failure: status is nonzero");
        check(result.failure == dana::ai::turn_failure::context_limit, "failure: context limit is classified");
        check(result.answer == "partial answer", "failure: partial answer is preserved for no-retry policy");
    }

} // namespace

int main() {
    test_chat_bridge();
    test_api_bridge();
    test_context_limit_classification();

    if (failures != 0) {
        std::cerr << failures << " bridge test(s) failed\n";
        return 1;
    }
    std::cout << "bridge tests passed\n";
    return 0;
}
