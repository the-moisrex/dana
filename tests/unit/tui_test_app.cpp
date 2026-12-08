#include "../../tui/acp/client.hpp"
#include "../../tui/app/app.hpp"
#include "../../tui/screen/screen.hpp"
#include "../../tui/terminal/terminal.hpp"

#include <print>
#include <string>

using namespace dana::tui;

namespace {

    int failures = 0;

    void check(bool condition, char const* what) {
        if (!condition) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    acp::update chunk(std::string text, std::string message_id) {
        acp::update value;
        value.kind       = "agent_message_chunk";
        value.text       = std::move(text);
        value.message_id = std::move(message_id);
        return value;
    }

    std::string render_text(app& ui) {
        screen frame(80, 24);
        int    cursor_x       = 0;
        int    cursor_y       = 0;
        bool   cursor_visible = false;
        ui.render(frame, cursor_x, cursor_y, cursor_visible);
        return frame.to_text();
    }

    void test_distinct_messages_stay_in_order() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app ui(term, client, options);
        ui.on_update(chunk("first reply", "m1"));
        ui.on_update(chunk("second reply", "m2"));

        std::string const text = render_text(ui);
        auto const        one  = text.find("first reply");
        auto const        two  = text.find("second reply");
        check(one != std::string::npos, "first reply is rendered");
        check(two != std::string::npos, "second reply is rendered");
        check(one < two, "replies keep their arrival order");
    }

    void test_chunks_with_the_same_id_merge() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app ui(term, client, options);
        ui.on_update(chunk("Hel", "m1"));
        ui.on_update(chunk("lo", "m1"));

        std::string const text = render_text(ui);
        check(text.find("Hello") != std::string::npos, "streaming chunks merge into one message");
    }

} // namespace

int main() {
    test_distinct_messages_stay_in_order();
    test_chunks_with_the_same_id_merge();
    return failures == 0 ? 0 : 1;
}
