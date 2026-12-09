#include "../../tui/acp/client.hpp"
#include "../../tui/app/app.hpp"
#include "../../tui/screen/screen.hpp"
#include "../../tui/terminal/terminal.hpp"
#include "../../tui/ui/theme.hpp"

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
        check(cursor_x == 3, "cursor sits at the composer text origin when empty");

        ui.handle_key(character(U'a'));
        ui.render(frame, cursor_x, cursor_y, cursor_visible);
        check(cursor_x == 4, "cursor advances one cell after one character");

        ui.handle_key(character(U'b'));
        ui.render(frame, cursor_x, cursor_y, cursor_visible);
        check(cursor_x == 5, "cursor advances with every character");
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

    void test_flag_autocomplete_for_a_prompt() {
        namespace fs = std::filesystem;

        // `.commit +appl<Tab>` must ask `commit --complete +appl` for its own
        // options instead of treating the token as a file path.
        std::error_code ec;
        fs::path const  dir = fs::temp_directory_path(ec) / ("dana_tui_flags_" + std::to_string(::getpid()));
        fs::create_directories(dir, ec);
        fs::path const script = dir / "prompt";
        {
            std::ofstream out(script);
            out << "#!/bin/sh\n"
                   "if [ \"$1\" = \"commit\" ] && [ \"$2\" = \"--complete\" ]; then\n"
                   "  case \"$3\" in\n"
                   "    +) printf '+apply\\tCommit tracked changes\\n+apply-all\\tCommit everything\\n' ;;\n"
                   "    -) printf -- '--head\\tLimit context\\n' ;;\n"
                   "  esac\n"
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
        options.provider.clear();

        app chain_ui(term, client, options);
        for (char32_t const ch : {U'.', U'c', U'o', U'm', U'm', U'i', U't', U' ', U'+', U'a', U'p', U'p', U'l'}) {
            chain_ui.handle_key(character(ch));
        }
        check(render_text(chain_ui).find("+apply-all") != std::string::npos, "flag popup lists the prompt's options");

        chain_ui.handle_key(special(key_kind::tab));
        std::string const after = render_text(chain_ui);
        check(after.find(".commit +apply") != std::string::npos, "Tab inserts the flag");
        check(after.find("options") == std::string::npos, "accepting a flag closes the popup");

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

    void test_markdown_code_keeps_its_background() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app ui(term, client, options);
        ui.on_update(chunk("```cpp\nint main() {}\n```", "m1"));

        screen frame(80, 24);
        int    cursor_x       = 0;
        int    cursor_y       = 0;
        bool   cursor_visible = false;
        ui.render(frame, cursor_x, cursor_y, cursor_visible);

        auto const code_bg = make_theme().code_bg;
        bool       found   = false;
        for (int y = 0; y < frame.height() && !found; ++y) {
            for (int x = 0; x < frame.width(); ++x) {
                if (frame.at(x, y).st.bg == code_bg) {
                    found = true;
                    break;
                }
            }
        }
        check(found, "markdown code block keeps its background colour");
    }

    void test_chain_output_is_visible() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update update;
        update.kind = "chain_output";
        update.text = "Output of command `echo hi`:\n\n```text\nhi\n```\n";
        ui.on_update(update);

        std::string const text = render_text(ui);
        check(text.find("Output of command") != std::string::npos, "chain output is shown");
        check(text.find("hi") != std::string::npos, "chain output keeps its body");
    }

    void test_list_output_renders_as_table() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update update;
        update.kind = "chain_output";
        update.text =
          "acp\tConnect to an external ACP agent.\n"
          "agents\tFind and embed agent instruction files.\n"
          "\n2 prompts\n";
        ui.on_update(update);

        std::string const text = render_text(ui);
        check(text.find("Prompt") != std::string::npos, "list output gets a header");
        check(text.find("acpConnect") == std::string::npos, "name and description are not glued");
        check(text.find("Connect to an external ACP agent.") != std::string::npos, "list description is preserved");
    }

    void test_scrolling_requests_full_redraw() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app ui(term, client, options);
        for (int index = 0; index < 40; ++index) {
            ui.on_update(chunk("line " + std::to_string(index) + "\n", "m" + std::to_string(index)));
        }

        screen frame(80, 24);
        int    cursor_x       = 0;
        int    cursor_y       = 0;
        bool   cursor_visible = false;
        ui.render(frame, cursor_x, cursor_y, cursor_visible);
        (void) ui.consume_redraw();

        key_event event;
        event.kind            = key_kind::mouse;
        event.mouse.wheel     = true;
        event.mouse.wheel_dir = -1;
        ui.handle_key(event);
        ui.render(frame, cursor_x, cursor_y, cursor_visible);
        check(ui.consume_redraw(), "scrolling invalidates the renderer baseline");
    }

    void test_user_message_renders_inline_markdown() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app                    ui(term, client, options);
        std::string_view const message = "**test**ing";
        for (char32_t const ch : decode_utf8(message)) {
            ui.handle_key(character(ch));
        }
        ui.handle_key(special(key_kind::enter));

        std::string const text = render_text(ui);
        check(text.find("**") == std::string::npos, "user message inline markdown is rendered");
        check(text.find("testing") != std::string::npos, "user message keeps the text without markers");
    }

} // namespace

int main() {
    test_distinct_messages_stay_in_order();
    test_chunks_with_the_same_id_merge();
    test_cursor_tracks_insertion_point();
    test_slash_autocomplete_filters_and_applies();
    test_slash_command_executes();
    test_dot_autocomplete_lists_tools();
    test_flag_autocomplete_for_a_prompt();
    test_markdown_code_keeps_its_background();
    test_chain_output_is_visible();
    test_list_output_renders_as_table();
    test_scrolling_requests_full_redraw();
    test_user_message_renders_inline_markdown();
    return failures == 0 ? 0 : 1;
}
