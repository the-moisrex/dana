#include "../../tui/acp/client.hpp"
#include "../../tui/app/app.hpp"
#include "../../tui/screen/screen.hpp"
#include "../../tui/terminal/terminal.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <print>
#include <string>
#include <unistd.h>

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

    key_event character(char32_t ch) {
        key_event event;
        event.kind = key_kind::character;
        event.ch   = ch;
        return event;
    }

    key_event special(key_kind kind) {
        key_event event;
        event.kind = kind;
        return event;
    }

    void test_cursor_tracks_insertion_point() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app    ui(term, client, options);
        screen frame(80, 24);
        int    cursor_x       = 0;
        int    cursor_y       = 0;
        bool   cursor_visible = false;

        ui.render(frame, cursor_x, cursor_y, cursor_visible);
        check(cursor_x == 2, "cursor sits at the composer text origin when empty");

        ui.handle_key(character(U'a'));
        ui.render(frame, cursor_x, cursor_y, cursor_visible);
        check(cursor_x == 3, "cursor advances one cell after one character");

        ui.handle_key(character(U'b'));
        ui.render(frame, cursor_x, cursor_y, cursor_visible);
        check(cursor_x == 4, "cursor advances with every character");
    }

    void test_slash_autocomplete_filters_and_applies() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app ui(term, client, options);
        ui.handle_key(character(U'/'));
        check(render_text(ui).find("commands") != std::string::npos, "slash opens the command popup");

        ui.handle_key(character(U'h'));
        check(render_text(ui).find("Help") != std::string::npos, "query filters the command list");

        ui.handle_key(special(key_kind::tab));
        check(render_text(ui).find("/help") != std::string::npos, "Tab inserts the selected command");
    }

    void test_slash_command_executes() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app ui(term, client, options);
        for (char32_t const ch : {U'/', U'h', U'e', U'l', U'p'}) {
            ui.handle_key(character(ch));
        }
        ui.handle_key(special(key_kind::enter));
        std::string const text = render_text(ui);
        check(text.find("Ctrl+P") != std::string::npos, "submitting a slash command runs it");
    }

    void test_dot_autocomplete_lists_tools() {
        namespace fs = std::filesystem;

        // A fake `prompt` on PATH keeps the test hermetic: `prompt list` just
        // has to print `name<TAB>summary` lines.
        std::error_code ec;
        fs::path const  dir = fs::temp_directory_path(ec) / ("dana_tui_tools_" + std::to_string(::getpid()));
        fs::create_directories(dir, ec);
        fs::path const script = dir / "prompt";
        {
            std::ofstream out(script);
            out << "#!/bin/sh\n"
                   "if [ \"$1\" = \"list\" ]; then\n"
                   "  printf 'files\\tEmbed files\\nread.grep\\tGrep files\\n'\n"
                   "fi\n";
        }
        fs::permissions(script, fs::perms::owner_all, ec);

        char const*       old_path = std::getenv("PATH");
        std::string const saved    = old_path != nullptr ? old_path : "";
        std::string const new_path = dir.string() + ":" + saved;
        ::setenv("PATH", new_path.c_str(), 1);

        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app ui(term, client, options);
        ui.handle_key(character(U'.'));
        ui.handle_key(character(U'f'));
        ui.handle_key(character(U'i'));
        check(render_text(ui).find("files") != std::string::npos, "dot opens the tool popup");

        ui.handle_key(special(key_kind::tab));
        check(render_text(ui).find(".files") != std::string::npos, "Tab inserts the selected tool");

        ::setenv("PATH", saved.c_str(), 1);
        fs::remove_all(dir, ec);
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
    test_cursor_tracks_insertion_point();
    test_slash_autocomplete_filters_and_applies();
    test_slash_command_executes();
    test_dot_autocomplete_lists_tools();
    return failures == 0 ? 0 : 1;
}
