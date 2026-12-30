#include "../../acp/session.hpp"
#include "../../core/sanitize.hpp"
#include "../../core/state.hpp"
#include "../../tui/acp/client.hpp"
#include "../../tui/app/app.hpp"
#include "../../tui/screen/screen.hpp"
#include "../../tui/terminal/terminal.hpp"
#include "../../tui/ui/theme.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>
#include <print>
#include <ranges>
#include <string>
#include <tuple>
#include <unistd.h>
#include <vector>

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

    std::string render_text_sized(app& ui, int width, int height) {
        screen frame(width, height);
        int    cursor_x       = 0;
        int    cursor_y       = 0;
        bool   cursor_visible = false;
        ui.render(frame, cursor_x, cursor_y, cursor_visible);
        return frame.to_text();
    }

    int row_of(std::string const& text, std::string_view needle) {
        auto const pos = text.find(needle);
        if (pos == std::string::npos) {
            return -1;
        }
        return static_cast<int>(std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(pos), '\n'));
    }

    std::pair<int, int> find_cell(screen const& frame, std::string_view needle) {
        for (int y = 0; y < frame.height(); ++y) {
            for (int x = 0; x + static_cast<int>(needle.size()) <= frame.width(); ++x) {
                bool matches = true;
                for (std::size_t index = 0; index < needle.size(); ++index) {
                    if (frame.at(x + static_cast<int>(index), y).ch != static_cast<char32_t>(needle.at(index))) {
                        matches = false;
                        break;
                    }
                }
                if (matches) {
                    return {x, y};
                }
            }
        }
        return {-1, -1};
    }

    std::pair<std::string, int> render_tab_line(app& ui, int width, int height) {
        screen frame(width, height);
        int    cursor_x       = 0;
        int    cursor_y       = 0;
        bool   cursor_visible = false;
        ui.render(frame, cursor_x, cursor_y, cursor_visible);
        std::string const text = frame.to_text();

        std::size_t start = 0;
        int         row   = 0;
        while (start <= text.size()) {
            auto const        end  = text.find('\n', start);
            std::string const line = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (line.find("×") != std::string::npos || line.find("‹") != std::string::npos ||
                line.find("›") != std::string::npos || line.find('+') != std::string::npos)
            {
                return {line, row};
            }
            ++row;
            start = end == std::string::npos ? std::string::npos : end + 1;
        }
        return {std::string{}, -1};
    }

    std::string tab_label_before(std::string const& line, std::size_t close_pos) {
        std::string const before = line.substr(0, close_pos);
        auto const        last   = before.find_last_not_of(' ');
        if (last == std::string::npos) {
            return {};
        }
        auto const        gap   = before.rfind("  ", last);
        std::size_t const begin = gap == std::string::npos ? 0 : gap + 2;
        auto const        first = before.find_first_not_of(' ', begin);
        if (first == std::string::npos || first > last) {
            return {};
        }
        return before.substr(first, last - first + 1);
    }

    key_event character(char32_t ch) {
        key_event event;
        event.kind = key_kind::character;
        event.ch   = ch;
        return event;
    }

    key_event ctrl(char32_t ch) {
        key_event event;
        event.kind = key_kind::character;
        event.ch   = ch;
        event.mods = mod_ctrl;
        return event;
    }

    std::filesystem::path scratch() {
        static std::atomic<int> counter{0};
        auto const dir = std::filesystem::temp_directory_path() /
                         std::format("tui-app-test-{}-{}", static_cast<std::int64_t>(::getpid()), counter.fetch_add(1));
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        return dir;
    }

    key_event special(key_kind kind) {
        key_event event;
        event.kind = kind;
        return event;
    }

    key_event mouse(int x, int y, bool press, bool motion, int button = 0) {
        key_event event;
        event.kind         = key_kind::mouse;
        event.mouse.x      = x;
        event.mouse.y      = y;
        event.mouse.button = button;
        event.mouse.press  = press;
        event.mouse.motion = motion;
        return event;
    }

    key_event wheel(int x, int y, int direction) {
        key_event event;
        event.kind            = key_kind::mouse;
        event.mouse.x         = x;
        event.mouse.y         = y;
        event.mouse.wheel     = true;
        event.mouse.wheel_dir = direction;
        return event;
    }

    std::size_t count_occurrences(std::string const& text, std::string_view needle) {
        std::size_t count = 0;
        std::size_t pos   = 0;
        while ((pos = text.find(needle, pos)) != std::string::npos) {
            ++count;
            pos += needle.size();
        }
        return count;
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

    void test_shift_enter_inserts_newline() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app ui(term, client, options);

        ui.handle_key(character(U'~'));
        key_event shift_enter;
        shift_enter.kind = key_kind::enter;
        shift_enter.mods = mod_shift;
        ui.handle_key(shift_enter);
        ui.handle_key(character(U'^'));

        std::string const text    = render_text(ui);
        auto const        tilde   = text.find('~');
        auto const        caret   = text.find('^');
        bool const        ordered = tilde != std::string::npos && caret != std::string::npos && caret > tilde;
        check(ordered, "Shift+Enter keeps both characters in the composer");
        if (ordered) {
            check(text.substr(tilde, caret - tilde).find('\n') != std::string::npos,
                  "Shift+Enter inserts a newline between the characters");
        }
    }

    void test_ctrl_j_inserts_newline() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app ui(term, client, options);

        ui.handle_key(character(U'~'));
        key_event ctrl_j;
        ctrl_j.kind = key_kind::enter;
        ctrl_j.mods = mod_ctrl;
        ui.handle_key(ctrl_j);
        ui.handle_key(character(U'^'));

        std::string const text    = render_text(ui);
        auto const        tilde   = text.find('~');
        auto const        caret   = text.find('^');
        bool const        ordered = tilde != std::string::npos && caret != std::string::npos && caret > tilde;
        check(ordered, "Ctrl+J keeps both characters in the composer");
        if (ordered) {
            check(text.substr(tilde, caret - tilde).find('\n') != std::string::npos,
                  "Ctrl+J inserts a newline between the characters");
        }
    }

    void test_composer_scrolls_to_keep_cursor_visible() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app ui(term, client, options);

        key_event shift_enter;
        shift_enter.kind = key_kind::enter;
        shift_enter.mods = mod_shift;
        for (int line = 0; line < 20; ++line) {
            if (line > 0) {
                ui.handle_key(shift_enter);
            }
            ui.handle_key(character(U'L'));
            ui.handle_key(character(static_cast<char32_t>(U'0' + static_cast<char32_t>(line / 10))));
            ui.handle_key(character(static_cast<char32_t>(U'0' + static_cast<char32_t>(line % 10))));
        }

        screen frame(80, 24);
        int    cursor_x       = 0;
        int    cursor_y       = 0;
        bool   cursor_visible = false;
        ui.render(frame, cursor_x, cursor_y, cursor_visible);
        std::string const text = frame.to_text();

        check(text.find("L19") != std::string::npos, "the composer scrolls to show the last line");
        check(text.find("L00") == std::string::npos, "the composer window drops lines above the cursor");
        check(cursor_y > 0 && cursor_y < 24, "the cursor stays inside the screen");
        check(cursor_visible, "the cursor stays visible while the composer scrolls");
    }

    void test_ctrl_p_from_extended_sequences_opens_palette() {
        terminal_session term;
        term.set_size(80, 24);
        app_options options;
        options.cwd = "/tmp";

        {
            acp::client client;
            app         ui(term, client, options);
            key_decoder decoder;
            for (auto const& event : decoder.feed("\x1b[112;5u")) {
                ui.handle_key(event);
            }
            check(render_text(ui).find("Commands") != std::string::npos, "CSI u Ctrl+P opens the palette");
        }
        {
            acp::client client;
            app         ui(term, client, options);
            key_decoder decoder;
            for (auto const& event : decoder.feed("\x1b[27;5;112~")) {
                ui.handle_key(event);
            }
            check(render_text(ui).find("Commands") != std::string::npos, "modifyOtherKeys Ctrl+P opens the palette");
        }
        {
            acp::client client;
            app         ui(term, client, options);
            key_decoder decoder;
            // 133 = 1 + Ctrl (4) + Num Lock (128), as Kitty reports it.
            for (auto const& event : decoder.feed("\x1b[112;133u")) {
                ui.handle_key(event);
            }
            check(render_text(ui).find("Commands") != std::string::npos, "Ctrl+P with Num Lock opens the palette");
        }
    }

    void test_palette_scrolls_and_grows() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app ui(term, client, options);
        ui.handle_key(ctrl(U'p'));
        std::string const first = render_text(ui);
        check(first.find("Commands") != std::string::npos, "Ctrl+P opens the palette");
        check(first.find("▌") != std::string::npos, "the selected command has a marker");
        check(first.find("1–") != std::string::npos, "the palette starts at the first command");
        check(first.find(" of ") != std::string::npos, "the palette shows a scroll counter when it overflows");

        for (int i = 0; i < 40; ++i) {
            ui.handle_key(special(key_kind::down));
        }
        std::string const scrolled = render_text(ui);
        check(scrolled.find("Commands") != std::string::npos, "the palette stays open while scrolling");
        check(scrolled.find("1–") == std::string::npos, "the palette scrolls past the first page");
        check(scrolled.find(" of ") != std::string::npos, "the scroll counter remains visible");

        for (char32_t const ch : {U'z', U'z', U'z', U'z'}) {
            ui.handle_key(character(ch));
        }
        std::string const empty = render_text(ui);
        check(empty.find("(no matching commands)") != std::string::npos, "an empty filter shows a placeholder");

        terminal_session tall;
        tall.set_size(80, 40);
        acp::client tall_client;
        app         tall_ui(tall, tall_client, options);
        tall_ui.handle_key(ctrl(U'p'));
        std::string const tall_text = render_text_sized(tall_ui, 80, 40);
        int const         short_h   = row_of(first, "└") - row_of(first, "Commands") + 1;
        int const         tall_h    = row_of(tall_text, "└") - row_of(tall_text, "Commands") + 1;
        check(tall_h > short_h, "the palette grows when the terminal has more room");
        check(tall_h > 20, "the palette uses the extra terminal height");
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

        // A fake `prompt` on PATH keeps the test hermetic: the TUI asks the
        // engine's whole-line completion (`--complete-line <current> ...`) for
        // prompt names, the same call the shell uses.
        std::error_code ec;
        fs::path const  dir = fs::temp_directory_path(ec) / ("dana_tui_tools_" + std::to_string(::getpid()));
        fs::create_directories(dir, ec);
        fs::path const script = dir / "prompt";
        {
            std::ofstream out(script);
            out << "#!/bin/sh\n"
                   "if [ \"$1\" = \"--complete-line\" ]; then\n"
                   "  case \"$2\" in\n"
                   "    .f*) printf '.files\\tEmbed files\\n.read.grep\\tGrep files\\n' ;;\n"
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

    void test_argument_autocomplete_uses_line_engine() {
        namespace fs = std::filesystem;

        // `.skill tu<Tab>` must ask the engine's whole-line completion (the same
        // one the shell uses), not just the TUI's local tool list.
        std::error_code ec;
        fs::path const  dir = fs::temp_directory_path(ec) / ("dana_tui_args_" + std::to_string(::getpid()));
        fs::create_directories(dir, ec);
        fs::path const script = dir / "prompt";
        {
            std::ofstream out(script);
            out << "#!/bin/sh\n"
                   "if [ \"$1\" = \"--complete-line\" ]; then\n"
                   "  case \"$2\" in\n"
                   "    tu) printf 'tui\\tThe TUI skill\\n' ;;\n"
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

        app ui(term, client, options);
        for (char32_t const ch : {U'.', U's', U'k', U'i', U'l', U'l', U' ', U't', U'u'}) {
            ui.handle_key(character(ch));
        }
        check(render_text(ui).find("The TUI skill") != std::string::npos, "argument popup uses the engine");

        ui.handle_key(special(key_kind::tab));
        check(render_text(ui).find(".skill tui") != std::string::npos, "Tab inserts the positional argument");

        ::setenv("PATH", saved.c_str(), 1);
        fs::remove_all(dir, ec);
    }

    void test_flag_autocomplete_for_a_prompt() {
        namespace fs = std::filesystem;

        // `.commit +appl<Tab>` must ask the engine's whole-line completion for
        // the prompt's own options instead of treating the token as a file path.
        std::error_code ec;
        fs::path const  dir = fs::temp_directory_path(ec) / ("dana_tui_flags_" + std::to_string(::getpid()));
        fs::create_directories(dir, ec);
        fs::path const script = dir / "prompt";
        {
            std::ofstream out(script);
            out << "#!/bin/sh\n"
                   "if [ \"$1\" = \"--complete-line\" ]; then\n"
                   "  case \"$2\" in\n"
                   "    +appl*) printf '+apply\\tCommit tracked changes\\n+apply-all\\tCommit everything\\n' ;;\n"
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
        check(found, "markdown code block keeps its background color");
    }

    void test_badge_renders_in_transcript() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app ui(term, client, options);
        ui.on_update(chunk("<badge color=\"success\">No changes requested</badge>", "m1"));

        std::string const text = render_text(ui);
        check(text.find("No changes requested") != std::string::npos, "badge label is shown in the transcript");
        check(text.find("<badge") == std::string::npos, "badge markup is not shown literally");

        screen frame(80, 24);
        int    cursor_x       = 0;
        int    cursor_y       = 0;
        bool   cursor_visible = false;
        ui.render(frame, cursor_x, cursor_y, cursor_visible);
        auto const success_bg = make_theme().success;
        bool       found      = false;
        for (int y = 0; y < frame.height() && !found; ++y) {
            for (int x = 0; x < frame.width(); ++x) {
                if (frame.at(x, y).st.bg == success_bg) {
                    found = true;
                    break;
                }
            }
        }
        check(found, "badge paints its background color in the transcript");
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
        update.text = "hi\n";
        ui.on_update(update);

        std::string const text = render_text(ui);
        check(text.find("hi") != std::string::npos, "chain output is shown");
    }

    void test_plain_chain_output_keeps_lines_and_drops_legend() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update update;
        update.kind  = "chain_output";
        update.plain = true;
        update.text  = std::string(dana::sanitize::kRedactionLegend) + "\nline one\nline two\n";
        ui.on_update(update);

        std::string const text = render_text(ui);
        check(text.find("redacted by the prompt pipeline") == std::string::npos,
              "plain output hides the model redaction legend");
        check(text.find("line one") != std::string::npos, "plain output keeps its first line");
        check(text.find("line two") != std::string::npos, "plain output keeps its later lines");
        int const first  = row_of(text, "line one");
        int const second = row_of(text, "line two");
        check(first >= 0 && second > first, "plain output preserves line breaks instead of joining a paragraph");
    }

    void test_bang_shortcut_expands_in_composer() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app ui(term, client, options);
        ui.handle_key(character(U'!'));
        ui.handle_key(character(U'l'));
        ui.handle_key(character(U's'));
        std::string const text = render_text(ui);
        check(text.find(".cli ls") != std::string::npos, "typing ! expands to .cli in the input box");
        check(text.find("!ls") == std::string::npos, "the raw ! shortcut is not left in the composer");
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
          "Prompt\tDescription\n"
          "acp\tConnect to an external ACP agent.\n"
          "agents\tFind and embed agent instruction files.\n"
          "\n2 prompts\n";
        ui.on_update(update);

        std::string const text = render_text(ui);
        check(text.find("Prompt") != std::string::npos, "list output gets a header");
        check(text.find("acpConnect") == std::string::npos, "name and description are not glued");
        check(text.find("Connect to an external ACP agent.") != std::string::npos, "list description is preserved");
    }

    void test_numbered_listing_keeps_line_breaks() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update update;
        update.kind = "chain_output";
        update.text =
          "Read file input.cpp, lines 1-3\n"
          "1: #include \"input.hpp\"\n"
          "2: \n"
          "3: int main() {}\n";
        ui.on_update(update);

        std::string const text = render_text(ui);
        check(text.find("input.cpp (lines 1-3)") != std::string::npos, "read header is merged into the file header");
        check(text.find("<file") == std::string::npos, "the raw file tag is not rendered");
        check(text.find("Read file input.cpp") == std::string::npos, "the separate Read file header is not repeated");
        check(text.find("1: #include") != std::string::npos, "first source line is shown");
        check(text.find("3: int main") != std::string::npos, "last source line is shown");
        check(text.find("1: #include \"input.hpp\" 2:") == std::string::npos,
              "source lines are not joined into a paragraph");
    }

    void test_thought_folds_and_ctrl_e_toggles() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update thought;
        thought.kind       = "agent_thought_chunk";
        thought.text       = "secret reasoning line\nsecond secret line\n";
        thought.message_id = "t1";
        ui.on_update(thought);

        std::string text = render_text(ui);
        check(text.find("thinking") != std::string::npos, "collapsed thinking shows a header");
        check(text.find("secret reasoning") == std::string::npos, "collapsed thinking hides its body");

        ui.handle_key(ctrl(U'e'));
        text = render_text(ui);
        check(text.find("secret reasoning") != std::string::npos, "Ctrl+E expands thinking");

        ui.handle_key(ctrl(U'e'));
        text = render_text(ui);
        check(text.find("secret reasoning") == std::string::npos, "Ctrl+E collapses thinking again");
    }

    void test_clicking_a_thought_header_expands_it() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update thought;
        thought.kind       = "agent_thought_chunk";
        thought.text       = "hidden reasoning\n";
        thought.message_id = "t1";
        ui.on_update(thought);

        std::string const before = render_text(ui);
        int const         row    = row_of(before, "thinking");
        check(row >= 0, "the thinking header is rendered");
        check(before.find("hidden reasoning") == std::string::npos, "the body starts folded");

        ui.handle_key(mouse(5, row, true, false));
        ui.handle_key(mouse(5, row, false, false));
        std::string const after = render_text(ui);
        check(after.find("hidden reasoning") != std::string::npos, "clicking the header expands the thought");
    }

    void test_tool_detail_folds() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update call;
        call.kind         = "tool_call";
        call.title        = "read file";
        call.status       = "completed";
        call.tool_call_id = "c1";
        ui.on_update(call);

        acp::update detail;
        detail.kind         = "tool_call_update";
        detail.tool_call_id = "c1";
        for (int index = 1; index <= 10; ++index) {
            detail.text += "detail-" + std::to_string(index) + "\n";
        }
        ui.on_update(detail);

        std::string const before = render_text(ui);
        check(before.find("detail-1") == std::string::npos, "the collapsed tool hides its output");
        check(before.find("detail-10") == std::string::npos, "the collapsed tool hides its tail");
        check(before.find("more line(s)") == std::string::npos, "the collapsed tool has no preview marker");

        int const row = row_of(before, "read file");
        check(row >= 0, "the tool header is rendered");
        ui.handle_key(mouse(5, row, true, false));
        ui.handle_key(mouse(5, row, false, false));
        std::string const after = render_text(ui);
        check(after.find("detail-1") != std::string::npos, "clicking the tool header expands its output");
        check(after.find("detail-10") != std::string::npos, "clicking the tool header expands the detail");
    }

    void test_read_file_output_folds_its_body() {
        terminal_session term;
        term.set_size(80, 60);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update update;
        update.kind = "chain_output";
        update.text = "<file name=\"input.cpp\">\nRead file input.cpp, lines 1-20\n";
        for (int index = 1; index <= 20; ++index) {
            update.text += std::to_string(index) + ": line " + std::to_string(index) + "\n";
        }
        ui.on_update(update);

        std::string const before = render_text_sized(ui, 80, 60);
        check(before.find("input.cpp (lines 1-20)") != std::string::npos,
              "the read header merges the line range into the file header");
        check(before.find("<file") == std::string::npos, "the raw file tag is not rendered");
        check(before.find("Read file input.cpp") == std::string::npos,
              "the separate Read file header is not shown inside the file block");
        check(before.find("1: line 1") != std::string::npos, "the folded body keeps its preview");
        check(before.find("20: line 20") == std::string::npos, "the folded body hides the tail");
        check(before.find("more line(s)") != std::string::npos, "the folded body advertises the fold");

        int const marker_row = row_of(before, "more line(s)");
        check(marker_row >= 0, "the fold marker row is found");
        ui.handle_key(mouse(5, marker_row, true, false));
        ui.handle_key(mouse(5, marker_row, false, false));
        std::string const after = render_text_sized(ui, 80, 60);
        check(after.find("20: line 20") != std::string::npos, "clicking the fold marker expands the body");

        int const row = row_of(after, "input.cpp (lines 1-20)");
        check(row >= 0, "the read header row is found");
        ui.handle_key(mouse(5, row, true, false));
        ui.handle_key(mouse(5, row, false, false));
        std::string const collapsed = render_text_sized(ui, 80, 60);
        check(collapsed.find("20: line 20") == std::string::npos, "clicking the read header collapses the body");
    }

    void test_file_tags_are_hidden_and_fences_bracket_the_code() {
        terminal_session term;
        term.set_size(80, 40);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update update;
        update.kind = "chain_output";
        update.text =
          "<file name=\"src/f.cpp\" symbol=\"f\">\n"
          "Symbol: f\n"
          "File: src/f.cpp:12\n"
          "\n"
          "```cpp\n"
          " 12: int f() { return 1; }\n"
          "```\n"
          "</file>\n";
        ui.on_update(update);

        std::string const text = render_text_sized(ui, 80, 40);
        check(text.find("src/f.cpp") != std::string::npos, "the file header shows the path");
        check(text.find("<file") == std::string::npos, "the opening file tag is not rendered");
        check(text.find("</file>") == std::string::npos, "the closing file tag is not rendered");
        check(text.find("File: src/f.cpp") == std::string::npos, "the redundant File: line is hidden");
        check(text.find("Symbol: f") != std::string::npos, "the symbol header stays visible");
        check(text.find("12: int f()") != std::string::npos, "the numbered code is rendered");

        int const fence_row = row_of(text, "─ cpp");
        int const code_row  = row_of(text, "12: int f()");
        check(fence_row >= 0 && code_row == fence_row + 1, "only one fence line precedes the code block");
    }

    void test_folded_chain_output_collapses_and_expands() {
        terminal_session term;
        term.set_size(80, 60);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update update;
        update.kind   = "chain_output";
        update.plain  = true;
        update.folded = true;
        for (int index = 1; index <= 20; ++index) {
            update.text += std::format("row-{:02}\n", index);
        }
        ui.on_update(update);

        std::string const before = render_text_sized(ui, 80, 60);
        check(before.find("row-01") != std::string::npos, "folded plain output keeps its first lines");
        check(before.find("row-20") == std::string::npos, "folded plain output hides its tail");
        check(before.find("more line(s)") != std::string::npos, "folded plain output advertises the fold");

        int const row = row_of(before, "row-01");
        check(row >= 0, "the folded output header row is found");
        ui.handle_key(mouse(5, row, true, false));
        ui.handle_key(mouse(5, row, false, false));
        std::string const after = render_text_sized(ui, 80, 60);
        check(after.find("row-20") != std::string::npos, "clicking the folded output expands it");

        // Without the tool fold flag, long plain output stays fully expanded.
        app         plain_ui(term, client, options);
        acp::update unfolded;
        unfolded.kind  = "chain_output";
        unfolded.plain = true;
        for (int index = 1; index <= 20; ++index) {
            unfolded.text += std::format("row-{:02}\n", index);
        }
        plain_ui.on_update(unfolded);
        std::string const plain_text = render_text_sized(plain_ui, 80, 60);
        check(plain_text.find("row-20") != std::string::npos, "unfolded plain output keeps its tail");
        check(plain_text.find("more line(s)") == std::string::npos, "unfolded plain output has no fold marker");
    }

    void test_folded_markdown_output_collapses() {
        terminal_session term;
        term.set_size(80, 60);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update update;
        update.kind   = "chain_output";
        update.folded = true;
        for (int index = 1; index <= 20; ++index) {
            update.text += std::format("- item {:02}\n", index);
        }
        ui.on_update(update);

        std::string const text = render_text_sized(ui, 80, 60);
        check(text.find("item 01") != std::string::npos, "folded markdown output keeps its preview");
        check(text.find("item 20") == std::string::npos, "folded markdown output hides its tail");
        check(text.find("more line(s)") != std::string::npos, "folded markdown output advertises the fold");
    }

    void test_tool_names_are_colored_in_composer_and_script() {
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::path const  dir = scratch();
        fs::create_directories(dir, ec);
        fs::path const script = dir / "prompt";
        {
            std::ofstream out(script);
            out << "#!/bin/sh\nexit 0\n";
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
        options.cwd      = "/tmp";
        options.provider = "";

        auto const render_frame = [](app& ui) {
            screen frame(80, 24);
            int    cursor_x       = 0;
            int    cursor_y       = 0;
            bool   cursor_visible = false;
            ui.render(frame, cursor_x, cursor_y, cursor_visible);
            return frame;
        };

        app ui(term, client, options);
        for (char32_t const ch : decode_utf8(".read x")) {
            ui.handle_key(character(ch));
        }
        auto const frame = render_frame(ui);
        auto const dot   = find_cell(frame, ".read");
        check(dot.first >= 0, "the composer renders the tool token");
        color read_color{};
        color base_color{};
        if (dot.first >= 0) {
            read_color = frame.at(dot.first, dot.second).st.fg;
            base_color = frame.at(dot.first + 6, dot.second).st.fg;
            check(read_color != base_color, "a tool token uses a distinct color from plain text");
            check((frame.at(dot.first, dot.second).st.attrs & attr_bold) != 0, "a tool token is bold");
            auto const again = render_frame(ui);
            check(again.at(dot.first, dot.second).st.fg == read_color, "a tool color is stable across renders");
        }

        app cli_ui(term, client, options);
        for (char32_t const ch : decode_utf8(".cli ls")) {
            cli_ui.handle_key(character(ch));
        }
        auto const cli_frame = render_frame(cli_ui);
        auto const cli_dot   = find_cell(cli_frame, ".cli");
        check(cli_dot.first >= 0, "the composer renders the second tool token");
        color cli_color{};
        if (cli_dot.first >= 0) {
            cli_color = cli_frame.at(cli_dot.first, cli_dot.second).st.fg;
            check(cli_color != read_color, "different tools get different colors");
            check(cli_color != base_color, "the second tool token is also colored");
        }

        app         script_ui(term, client, options);
        acp::update script_update;
        script_update.kind = "chain_script";
        script_update.text = ".read a\n.cli ls\n";
        script_ui.on_update(script_update);
        auto const script_frame = render_frame(script_ui);
        auto const script_read  = find_cell(script_frame, ".read");
        auto const script_cli   = find_cell(script_frame, ".cli");
        check(script_read.first >= 0 && script_cli.first >= 0, "the script panel renders both tool tokens");
        if (script_read.first >= 0 && script_cli.first >= 0) {
            check(script_frame.at(script_read.first, script_read.second).st.fg == read_color,
                  "the script panel reuses the tool color");
            check(script_frame.at(script_cli.first, script_cli.second).st.fg == cli_color,
                  "the script panel keeps tool colors distinct");
        }

        ::setenv("PATH", saved.c_str(), 1);
        fs::remove_all(dir, ec);
    }

    void test_new_session_placeholder_clears_on_submit() {
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::path const  dir = scratch();
        fs::create_directories(dir, ec);
        fs::path const state_dir = dir / "state";
        fs::create_directories(state_dir, ec);
        ::setenv("PROMPT_STATE_DIR", state_dir.c_str(), 1);

        fs::path const script = dir / "prompt";
        {
            std::ofstream out(script);
            out << "#!/usr/bin/env python3\n"
                   "import json, sys\n"
                   "for line in sys.stdin:\n"
                   "    try:\n"
                   "        msg = json.loads(line)\n"
                   "    except Exception:\n"
                   "        continue\n"
                   "    if 'id' not in msg:\n"
                   "        continue\n"
                   "    method = msg.get('method', '')\n"
                   "    if method == 'initialize':\n"
                   "        result = {'protocolVersion': 1, 'agentCapabilities': {'loadSession': True}, 'agents': []}\n"
                   "    elif method == 'session/new':\n"
                   "        result = {'sessionId': 'sess_fake'}\n"
                   "    elif method == 'session/prompt':\n"
                   "        result = {'stopReason': 'end_turn'}\n"
                   "    else:\n"
                   "        result = {}\n"
                   "    sys.stdout.write(json.dumps({'jsonrpc': '2.0', 'id': msg['id'], 'result': result}) + '\\n')\n"
                   "    sys.stdout.flush()\n";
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
        options.cwd      = dir.string();
        options.provider = "";
        app         ui(term, client, options);
        std::string error;
        check(client.spawn({script.string(), "--acp-agent", "--chain"}, dir.string(), error),
              "the fake ACP agent spawns");
        check(client.initialize(error), "the fake ACP agent initializes");
        check(ui.start(error), "the fake ACP agent starts the TUI");

        ui.handle_key(ctrl(U'n'));
        check(render_text(ui).find("New session.") != std::string::npos,
              "a fresh tab starts with the New session placeholder");
        ui.handle_key(character(U'h'));
        ui.handle_key(character(U'i'));
        ui.handle_key(special(key_kind::enter));
        std::string const text = render_text(ui);
        check(text.find("New session.") == std::string::npos, "submitting removes the placeholder");
        check(text.find("hi") != std::string::npos, "submitting shows the user message");

        client.stop();
        ::setenv("PATH", saved.c_str(), 1);
        fs::remove_all(dir, ec);
    }

    void test_drag_highlights_transcript_selection() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update update;
        update.kind = "chain_output";
        update.text = "alpha beta gamma\nsecond line here\n";
        ui.on_update(update);

        screen frame(80, 24);
        int    cursor_x       = 0;
        int    cursor_y       = 0;
        bool   cursor_visible = false;
        ui.render(frame, cursor_x, cursor_y, cursor_visible);

        // Press on the first body row, then drag to the second.
        ui.handle_key(mouse(2, 1, true, false));
        ui.handle_key(mouse(8, 2, true, true));
        frame.clear();
        ui.render(frame, cursor_x, cursor_y, cursor_visible);

        check((frame.at(2, 1).st.attrs & attr_reverse) != 0, "drag highlights the anchor row");
        check((frame.at(5, 2).st.attrs & attr_reverse) != 0, "drag extends the highlight to the focus row");
        check((frame.at(2, 3).st.attrs & attr_reverse) == 0, "highlight does not spill past the focus row");
    }

    void test_drag_autoscrolls_at_body_edges() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        std::string text;
        for (int index = 0; index < 40; ++index) {
            text += "line " + std::to_string(index) + "\n";
        }
        acp::update update;
        update.kind = "chain_output";
        update.text = text;
        ui.on_update(update);

        (void) render_text(ui); // establish max_scroll_
        key_event home;
        home.kind = key_kind::home;
        home.mods = mod_ctrl;
        ui.handle_key(home);
        check(render_text(ui).find("line 0") != std::string::npos, "Ctrl+Home shows the top");

        // Hold the button below the body; the view must keep scrolling toward
        // the bottom on its own while the drag stays active.
        ui.handle_key(mouse(2, 1, true, false));
        ui.handle_key(mouse(2, 23, true, true));
        std::string scrolled;
        for (int frame = 0; frame < 12; ++frame) {
            scrolled = render_text(ui);
        }
        check(scrolled.find("line 39") != std::string::npos, "dragging below the body auto-scrolls down");
    }

    void test_right_click_opens_selection_menu() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update update;
        update.kind = "chain_output";
        update.text = "hello world\nsecond line\n";
        ui.on_update(update);
        (void) render_text(ui);

        ui.handle_key(mouse(2, 1, true, false));
        ui.handle_key(mouse(8, 2, true, true));
        ui.handle_key(mouse(10, 10, true, false, /*button=*/2));

        std::string const menu = render_text(ui);
        check(menu.find("Copy selection") != std::string::npos, "right-click opens the selection menu");
        check(menu.find("Copy all") != std::string::npos, "the menu offers copy all");

        ui.handle_key(special(key_kind::escape));
        check(render_text(ui).find("Copy selection") == std::string::npos, "Esc closes the menu");
    }

    void type_text(app& ui, std::string_view text) {
        for (char32_t const ch : decode_utf8(text)) {
            ui.handle_key(character(ch));
        }
    }

    key_event ctrl_key(char32_t ch) {
        key_event event;
        event.kind = key_kind::character;
        event.ch   = ch;
        event.mods = mod_ctrl;
        return event;
    }

    key_event modified_special(key_kind kind, std::uint8_t mods) {
        key_event event;
        event.kind = kind;
        event.mods = mods;
        return event;
    }

    void test_word_backspace_in_composer() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app ui(term, client, options);
        type_text(ui, "hello world");
        ui.handle_key(modified_special(key_kind::backspace, mod_alt));
        check(render_text(ui).find("hello world") == std::string::npos, "Alt+Backspace deletes the last word");
        check(render_text(ui).find("hello") != std::string::npos, "Alt+Backspace keeps the earlier word");

        type_text(ui, "again");
        ui.handle_key(modified_special(key_kind::backspace, mod_ctrl));
        check(render_text(ui).find("again") == std::string::npos, "Ctrl+Backspace deletes the last word");
        check(render_text(ui).find("hello") != std::string::npos, "Ctrl+Backspace keeps the earlier word");

        ui.handle_key(special(key_kind::backspace));
        check(render_text(ui).find("hello") != std::string::npos, "plain Backspace keeps the word");

        // The same shortcut decoded from a split ESC DEL sequence (ESC and DEL
        // arriving in separate reads) still deletes a whole word.
        key_decoder decoder;
        for (auto const& event : decoder.feed("\x1b")) {
            ui.handle_key(event);
        }
        for (auto const& event : decoder.feed("\x7f")) {
            ui.handle_key(event);
        }
        check(render_text(ui).find("hell") == std::string::npos, "split ESC DEL deletes the last word");
        check(render_text(ui).find("hello") == std::string::npos, "split ESC DEL is one word deletion");
    }

    void test_up_recalls_history_with_a_draft() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app ui(term, client, options);
        type_text(ui, "first command");
        ui.handle_key(special(key_kind::enter));
        type_text(ui, "second command");
        ui.handle_key(special(key_kind::enter));

        type_text(ui, "draft");
        ui.handle_key(special(key_kind::up));
        check(render_text(ui).find("second command") != std::string::npos, "Up recalls history even with a draft");
        ui.handle_key(special(key_kind::up));
        check(render_text(ui).find("first command") != std::string::npos, "Up walks back through history");
        ui.handle_key(special(key_kind::down));
        ui.handle_key(special(key_kind::down));
        check(render_text(ui).find("draft") != std::string::npos, "Down restores the draft past the newest entry");
    }

    void test_up_recalls_most_recent_command_first() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = scratch().string();

        app ui(term, client, options);
        for (std::string_view const message : {"frequent", "frequent", "frequent", "recent once"}) {
            type_text(ui, message);
            ui.handle_key(special(key_kind::enter));
        }

        ui.handle_key(special(key_kind::up));
        check(render_text(ui).find("recent once") != std::string::npos,
              "Up recalls the most recent command even if an older one is more frequent");
        ui.handle_key(special(key_kind::up));
        check(render_text(ui).find("frequent") != std::string::npos, "Up then walks older history");
    }

    void test_ctrl_r_searches_history_fuzzily() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app ui(term, client, options);
        for (std::string_view const message : {"git status", "git commit -m fix", "read file"}) {
            type_text(ui, message);
            ui.handle_key(special(key_kind::enter));
        }

        // Clear the transcript so only the composer can show the applied entry.
        ui.handle_key(ctrl_key(U'l'));
        check(render_text(ui).find("git commit") == std::string::npos, "transcript cleared before the search");

        ui.handle_key(ctrl_key(U'r'));
        check(render_text(ui).find("History") != std::string::npos, "Ctrl+R opens the history overlay");

        type_text(ui, "commit");
        std::string const filtered = render_text(ui);
        check(filtered.find("git commit -m fix") != std::string::npos, "fuzzy query keeps the matching entry");
        check(filtered.find("read file") == std::string::npos, "fuzzy query drops non-matching entries");

        ui.handle_key(special(key_kind::enter));
        std::string const applied = render_text(ui);
        check(applied.find("History") == std::string::npos, "Enter closes the history overlay");
        check(applied.find("git commit -m fix") != std::string::npos, "Enter inserts the match into the composer");
    }

    void test_history_ranks_by_usage_count() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = scratch().string();

        app ui(term, client, options);
        for (std::string_view const message : {"old command", "frequent", "old command", "frequent", "frequent"}) {
            type_text(ui, message);
            ui.handle_key(special(key_kind::enter));
        }

        ui.handle_key(ctrl_key(U'l'));
        ui.handle_key(ctrl_key(U'r'));
        std::string const rendered     = render_text(ui);
        int const         frequent_row = row_of(rendered, "frequent");
        int const         old_row      = row_of(rendered, "old command");
        check(frequent_row >= 0 && old_row >= 0, "both history entries are shown");
        check(frequent_row < old_row, "the more frequently used command ranks above the older one");
    }

    void test_history_search_hides_duplicates() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app ui(term, client, options);
        // Non-consecutive repeats survive the composer's consecutive dedupe, so
        // the overlay is what has to collapse them.
        for (std::string_view const message : {"alpha", "repeat me", "beta", "repeat me"}) {
            type_text(ui, message);
            ui.handle_key(special(key_kind::enter));
        }

        ui.handle_key(ctrl_key(U'l'));
        ui.handle_key(ctrl_key(U'r'));
        type_text(ui, "repeat");

        std::string const rendered = render_text(ui);
        std::size_t       count    = 0;
        for (std::size_t pos = rendered.find("repeat me"); pos != std::string::npos;
             pos             = rendered.find("repeat me", pos + 1))
        {
            ++count;
        }
        check(count == 1, "the history box shows each duplicate once");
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

    void test_user_message_table_renders() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app                    ui(term, client, options);
        std::string_view const message = "| name | value |\n| --- | ---: |\n| **alpha** | 1 |";
        for (char32_t const ch : decode_utf8(message)) {
            ui.handle_key(character(ch));
        }
        ui.handle_key(special(key_kind::enter));

        std::string const text = render_text(ui);
        check(text.find("┌") != std::string::npos, "a user-message table gets a box border");
        check(text.find("**") == std::string::npos, "a user-message table parses inline markdown");
        check(text.find("alpha") != std::string::npos && text.find("value") != std::string::npos,
              "a user-message table keeps its cells");
    }

    void test_script_panel_strips_note_and_renders_markdown() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update update;
        update.kind = "chain_script";
        update.text = ".note \"**bold** <badge color=\\\"success\\\">ok</badge>\"\n";
        ui.on_update(update);

        std::string const text = render_text(ui);
        check(text.find(".note") == std::string::npos, "the script panel strips the .note wrapper");
        check(text.find("**") == std::string::npos, "the script panel parses note markdown");
        check(text.find("bold") != std::string::npos, "the script panel keeps the note text");
        check(text.find("ok") != std::string::npos, "the script panel renders badges inside notes");
        check(text.find("<badge") == std::string::npos, "the script panel consumes badge markup");

        update.text = ".note \"hello\" .ai.gap\n";
        ui.on_update(update);
        std::string const chain_text = render_text(ui);
        check(chain_text.find(".note \"hello\" .ai.gap") != std::string::npos,
              "a real chain line stays verbatim in the script panel");
    }

    void test_script_panel_keeps_multiline_note_quotes_together() {
        terminal_session term;
        term.set_size(100, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update update;
        update.kind = "chain_script";
        update.text = ".note \"first line\nsecond line\n\"\n.commit +apply-all .chat.gap\n";
        ui.on_update(update);

        std::string const text = render_text_sized(ui, 100, 24);
        check(text.find("first line") != std::string::npos, "the multiline note is rendered from its start");
        check(text.find("second line") != std::string::npos, "the multiline note keeps its later lines");
        check(text.find(".commit +apply-all .chat.gap") != std::string::npos,
              "the chain command after the note is shown");
        check(text.find("\n  \"") == std::string::npos, "the closing quote does not leak onto its own line");
    }

    void test_explicit_note_message_strips_wrapper() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app                    ui(term, client, options);
        std::string_view const message = ".note \"**note** text\"";
        for (char32_t const ch : decode_utf8(message)) {
            ui.handle_key(character(ch));
        }
        ui.handle_key(special(key_kind::enter));

        std::string const text = render_text(ui);
        check(text.find(".note") == std::string::npos, "a typed .note is not shown in the user box");
        check(text.find("**") == std::string::npos, "a typed .note is rendered as markdown");
        check(text.find("note text") != std::string::npos, "a typed .note keeps its text");
    }

    void test_session_preview_uses_stored_title_and_mode() {
        auto const dir = scratch();
        ::setenv("PROMPT_STATE_DIR", dir.c_str(), 1);

        std::string                 error;
        dana::state::session_record session;
        session.id        = "sess_preview";
        session.kind      = "tui";
        session.directory = dir.string();
        session.title     = "A stored title";
        session.provider  = ""; // chain session: scripts stay verbatim
        check(dana::state::create_session(session, error), "the preview session is created");

        dana::state::message_record message;
        message.id         = "sess_preview-m0";
        message.session_id = "sess_preview";
        message.role       = "user";
        message.seq        = 0;
        message.data       = R"({"text":".note **bold**"})";
        check(dana::state::replace_messages("sess_preview", {message}, error), "the preview session has a message");

        terminal_session term;
        term.set_size(140, 40);
        acp::client client;
        app_options options;
        options.cwd      = dir.string();
        options.provider = "openai"; // live session is chat, preview is chain

        app ui(term, client, options);
        ui.handle_key(ctrl(U'o'));

        screen frame(140, 40);
        int    cursor_x       = 0;
        int    cursor_y       = 0;
        bool   cursor_visible = false;
        ui.render(frame, cursor_x, cursor_y, cursor_visible);
        std::string const text = frame.to_text();
        check(text.find("A stored title") != std::string::npos, "the session list shows the stored title");
        check(text.find("Preview") != std::string::npos, "the preview header is shown");
        check(text.find("**bold**") == std::string::npos, "the preview parses a stored note as markdown");
        check(text.find(".note") == std::string::npos, "the preview strips the .note wrapper");
        check(text.find("bold") != std::string::npos, "the note text is still shown");

        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    void test_session_rename_persists() {
        auto const dir = scratch();
        ::setenv("PROMPT_STATE_DIR", dir.c_str(), 1);

        std::string                 error;
        dana::state::session_record session;
        session.id        = "sess_rename";
        session.kind      = "tui";
        session.directory = dir.string();
        session.title     = "Old title";
        check(dana::state::create_session(session, error), "the rename session is created");

        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = dir.string();

        app ui(term, client, options);
        ui.handle_key(ctrl(U'o'));
        ui.handle_key(character(U'r'));

        // Clear the prefilled title, then type the new one.
        for (int i = 0; i < 24; ++i) {
            ui.handle_key(special(key_kind::backspace));
        }
        for (char32_t const ch : decode_utf8("Renamed session")) {
            ui.handle_key(character(ch));
        }
        ui.handle_key(special(key_kind::enter));

        auto const stored = dana::state::load_session("sess_rename", error);
        check(stored.has_value() && stored->title == "Renamed session",
              "renaming from the sessions overlay persists the title");

        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    void test_turn_picker_reverts_and_forks() {
        auto const dir = scratch();
        ::setenv("PROMPT_STATE_DIR", dir.c_str(), 1);

        std::string               error;
        dana::acp::session_record record;
        record.id      = "sess_turns_ui";
        record.kind    = "tui";
        record.cwd     = dir;
        record.title   = "Turn test";
        record.created = 100;
        record.updated = 100;
        for (auto const& text : {"first prompt", "second prompt", "third prompt"}) {
            dana::acp::append_turn_boundary(record, text);
            record.history.push_back(nlohmann::json{
              {"role", "user"},
              {"text",   text}
            });
            record.history.push_back(nlohmann::json{
              {"role",                   "assistant"},
              {"text", "answer " + std::string(text)}
            });
            record.timeline.push_back(nlohmann::json{
              {"kind", "user"},
              {"text",   text}
            });
            record.timeline.push_back(nlohmann::json{
              {"kind",                   "assistant"},
              {"text", "answer " + std::string(text)}
            });
        }
        check(dana::acp::save(record, error), "the turn-picker session is saved");

        terminal_session term;
        term.set_size(100, 30);
        acp::client client;
        app_options options;
        options.cwd = dir.string();
        app ui(term, client, options);

        // Open the stored session as a tab (not live in the agent).
        ui.handle_key(ctrl(U'o'));
        ui.handle_key(special(key_kind::enter));
        check(render_text(ui).find("third prompt") != std::string::npos, "the stored conversation is loaded");

        // Palette -> Fork from turn; the default selection is head (all turns).
        ui.handle_key(ctrl(U'p'));
        for (char32_t const ch : decode_utf8("fork")) {
            ui.handle_key(character(ch));
        }
        ui.handle_key(special(key_kind::enter));
        check(render_text(ui).find("Fork from turn") != std::string::npos, "the fork picker opens");
        ui.handle_key(special(key_kind::enter));

        dana::state::session_filter filter;
        filter.kind         = "tui";
        auto const sessions = dana::state::list_sessions(filter, error);
        check(sessions.size() == 2, "forking opens a second stored session");
        bool found_fork = false;
        for (auto const& item : sessions) {
            if (item.id == "sess_turns_ui") {
                continue;
            }
            auto const forked = dana::acp::load(item.id, error);
            found_fork        = forked.has_value() && forked->fork_session_id == "sess_turns_ui" &&
                                dana::acp::turn_boundary_count(*forked) == 3;
        }
        check(found_fork, "the forked session records its provenance and prefix");

        // Close the fork tab to return to the source session.
        ui.handle_key(ctrl(U'w'));
        check(render_text(ui).find("third prompt") != std::string::npos, "the source session is active again");

        // Palette -> Revert to turn puts the selected message in the composer
        // without touching the stored session yet.
        ui.handle_key(ctrl(U'p'));
        for (char32_t const ch : decode_utf8("revert")) {
            ui.handle_key(character(ch));
        }
        ui.handle_key(special(key_kind::enter));
        std::string const picker = render_text(ui);
        check(picker.find("Revert to turn") != std::string::npos, "the revert picker opens");
        check(picker.find("first prompt") != std::string::npos, "the picker lists turn previews");
        ui.handle_key(special(key_kind::enter));

        auto const pending = render_text(ui);
        check(pending.find("revert to turn 3") != std::string::npos, "revert puts the message in edit mode");
        check(pending.find("third prompt") != std::string::npos, "the selected message is in the composer");
        auto const untouched = dana::acp::load("sess_turns_ui", error);
        check(untouched.has_value() && dana::acp::turn_boundary_count(*untouched) == 3,
              "starting a revert leaves the stored session unchanged");

        // Esc cancels the whole revert and restores the previous draft.
        ui.handle_key(special(key_kind::escape));
        check(render_text_sized(ui, 100, 30).find("revert cancelled") != std::string::npos,
              "Esc cancels the pending revert");
        auto const cancelled = dana::acp::load("sess_turns_ui", error);
        check(cancelled.has_value() && dana::acp::turn_boundary_count(*cancelled) == 3,
              "cancelling a revert leaves the session untouched");

        // Revert again, edit the message, and submit: this forks before the
        // selected turn and closes the old session tab.
        ui.handle_key(ctrl(U'p'));
        for (char32_t const ch : decode_utf8("revert")) {
            ui.handle_key(character(ch));
        }
        ui.handle_key(special(key_kind::enter));
        ui.handle_key(special(key_kind::enter));
        for (char32_t const ch : decode_utf8(" edited")) {
            ui.handle_key(character(ch));
        }
        ui.handle_key(special(key_kind::enter));

        auto const source = dana::acp::load("sess_turns_ui", error);
        check(source.has_value() && dana::acp::turn_boundary_count(*source) == 3,
              "committing a revert keeps the previous session as the fork source");
        auto const all               = dana::state::list_sessions(filter, error);
        bool       found_revert_fork = false;
        for (auto const& item : all) {
            if (item.id == "sess_turns_ui") {
                continue;
            }
            auto const forked = dana::acp::load(item.id, error);
            if (forked && forked->fork_session_id == "sess_turns_ui" && dana::acp::turn_boundary_count(*forked) == 2) {
                found_revert_fork = true;
            }
        }
        check(found_revert_fork, "submitting a revert forks the turns before the selected one");
        std::string const edited = render_text_sized(ui, 100, 30);
        check(edited.find("third prompt edited") != std::string::npos,
              "the edited message is submitted in the new branch");
        check(edited.find("answer third prompt") == std::string::npos,
              "the edited branch drops the selected turn and later ones");

        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    void test_context_menu_reverts_and_forks_turns() {
        auto const dir = scratch();
        ::setenv("PROMPT_STATE_DIR", dir.c_str(), 1);

        std::string               error;
        dana::acp::session_record record;
        record.id      = "sess_context_turns";
        record.kind    = "tui";
        record.cwd     = dir;
        record.title   = "Context turn test";
        record.created = 100;
        record.updated = 100;
        for (auto const& text : {"first prompt", "second prompt", "third prompt"}) {
            dana::acp::append_turn_boundary(record, text);
            record.history.push_back(nlohmann::json{
              {"role", "user"},
              {"text",   text}
            });
            record.history.push_back(nlohmann::json{
              {"role",                   "assistant"},
              {"text", "answer " + std::string(text)}
            });
            record.timeline.push_back(nlohmann::json{
              {"kind", "user"},
              {"text",   text}
            });
            record.timeline.push_back(nlohmann::json{
              {"kind",                   "assistant"},
              {"text", "answer " + std::string(text)}
            });
        }
        check(dana::acp::save(record, error), "the context-menu session is saved");

        terminal_session term;
        term.set_size(100, 30);
        acp::client client;
        app_options options;
        options.cwd = dir.string();
        app ui(term, client, options);

        ui.handle_key(ctrl(U'o'));
        ui.handle_key(special(key_kind::enter));
        std::string const loaded = render_text_sized(ui, 100, 30);
        int const         row    = row_of(loaded, "second prompt");
        check(row >= 0, "the second turn is rendered");

        // Right-click a message in turn 2: the menu offers revert/fork for it.
        ui.handle_key(mouse(8, row, true, false, /*button=*/2));
        std::string const menu = render_text_sized(ui, 100, 30);
        check(menu.find("Revert to turn 2") != std::string::npos, "the menu offers reverting to the message's turn");
        check(menu.find("Fork from turn 2") != std::string::npos, "the menu offers forking from the message's turn");

        // Copy all (index 1) -> down to Fork (index 5).
        for (int i = 0; i < 4; ++i) {
            ui.handle_key(special(key_kind::down));
        }
        ui.handle_key(special(key_kind::enter));

        dana::state::session_filter filter;
        filter.kind         = "tui";
        auto const sessions = dana::state::list_sessions(filter, error);
        check(sessions.size() == 2, "forking from the context menu opens a new session");
        bool found_fork = false;
        for (auto const& item : sessions) {
            if (item.id == "sess_context_turns") {
                continue;
            }
            auto const forked = dana::acp::load(item.id, error);
            found_fork        = forked.has_value() && forked->fork_session_id == "sess_context_turns" &&
                                dana::acp::turn_boundary_count(*forked) == 1;
        }
        check(found_fork, "the context-menu fork keeps turns before the clicked turn");

        // Close the fork tab to return to the source session.
        ui.handle_key(ctrl(U'w'));
        std::string const source     = render_text_sized(ui, 100, 30);
        int const         source_row = row_of(source, "second prompt");
        check(source_row >= 0, "the source session is active again");

        // Revert from the context menu edits the clicked message; Esc cancels.
        ui.handle_key(mouse(8, source_row, true, false, /*button=*/2));
        // Copy all (index 1) -> down to Revert (index 4).
        for (int i = 0; i < 3; ++i) {
            ui.handle_key(special(key_kind::down));
        }
        ui.handle_key(special(key_kind::enter));
        check(render_text_sized(ui, 100, 30).find("revert to turn 2") != std::string::npos,
              "context-menu revert puts the message in edit mode");
        ui.handle_key(special(key_kind::escape));
        auto const untouched = dana::acp::load("sess_context_turns", error);
        check(untouched.has_value() && dana::acp::turn_boundary_count(*untouched) == 3,
              "cancelling a context-menu revert leaves the source untouched");

        // Revert again and submit: fork before turn 2 and close the old tab.
        ui.handle_key(mouse(8, source_row, true, false, /*button=*/2));
        for (int i = 0; i < 3; ++i) {
            ui.handle_key(special(key_kind::down));
        }
        ui.handle_key(special(key_kind::enter));
        ui.handle_key(special(key_kind::enter));

        auto const source_after = dana::acp::load("sess_context_turns", error);
        check(source_after.has_value() && dana::acp::turn_boundary_count(*source_after) == 3,
              "committing a context-menu revert keeps the previous session");
        auto const all               = dana::state::list_sessions(filter, error);
        bool       found_revert_fork = false;
        for (auto const& item : all) {
            if (item.id == "sess_context_turns") {
                continue;
            }
            auto const forked = dana::acp::load(item.id, error);
            if (
              forked && forked->fork_session_id == "sess_context_turns" && dana::acp::turn_boundary_count(*forked) == 1)
            {
                found_revert_fork = true;
            }
        }
        check(found_revert_fork, "the context-menu revert forks before the clicked turn");
        std::string const reverted = render_text_sized(ui, 100, 30);
        check(reverted.find("second prompt") != std::string::npos,
              "the clicked message is submitted in the new branch");
        check(reverted.find("answer second prompt") == std::string::npos, "the reverted branch drops the clicked turn");

        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    void test_tab_bar_scrolls_and_closes() {
        auto const dir = scratch();
        ::setenv("PROMPT_STATE_DIR", dir.c_str(), 1);

        std::string error;
        for (int i = 0; i < 8; ++i) {
            dana::state::session_record session;
            session.id           = "sess_tab_" + std::to_string(i);
            session.kind         = "tui";
            session.directory    = dir.string();
            session.title        = "A very long session title number " + std::to_string(i);
            session.time_updated = 100 + i;
            check(dana::state::create_session(session, error), "a tab session is created");
        }

        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = dir.string();
        app ui(term, client, options);

        // Open five different sessions as tabs, then move the active tab into
        // the middle so both overflow arrows are visible.
        for (int i = 0; i < 5; ++i) {
            ui.handle_key(ctrl(U'o'));
            for (int down = 0; down < i; ++down) {
                ui.handle_key(special(key_kind::down));
            }
            ui.handle_key(special(key_kind::enter));
        }
        for (int i = 0; i < 4; ++i) {
            key_event next;
            next.kind = key_kind::tab;
            next.mods = mod_ctrl;
            ui.handle_key(next);
        }


        auto [line, row] = render_tab_line(ui, 80, 24);
        check(line.find("×") == std::string::npos, "close buttons stay hidden until hovered");
        check(line.find("│") == std::string::npos, "tabs are not separated by vertical bars");
        check(line.find('+') != std::string::npos, "the tab strip has a new-tab button");
        check(line.find("‹") != std::string::npos, "the tab strip shows a left overflow arrow");
        check(line.find("›") != std::string::npos, "the tab strip shows a right overflow arrow");

        // Wheel up scrolls the strip toward the newer tabs.
        ui.handle_key(wheel(1, 0, -1));
        std::tie(line, row) = render_tab_line(ui, 80, 24);
        check(line.find("‹") != std::string::npos, "the scrolled strip still tracks the left edge");

        // Hovering a tab reveals its close button.
        ui.handle_key(mouse(2, row, false, true, /*button=*/3));
        std::tie(line, row)          = render_tab_line(ui, 80, 24);
        std::size_t const close_byte = line.find("×");
        check(close_byte != std::string::npos, "hovering a tab shows its close button");
        if (close_byte != std::string::npos) {
            int column = 0;
            for (char32_t const cp : decode_utf8(line.substr(0, close_byte))) {
                column += codepoint_width(cp);
            }
            std::size_t const before = count_occurrences(line, "A very long");
            ui.handle_key(mouse(column, row, true, false));
            ui.handle_key(mouse(0, row + 1, false, true, /*button=*/3));
            std::tie(line, row) = render_tab_line(ui, 80, 24);
            check(count_occurrences(line, "A very long") == before - 1, "clicking a tab's close button closes it");
        }

        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    void test_tab_bar_fits_without_wrapping() {
        auto const dir = scratch();
        ::setenv("PROMPT_STATE_DIR", dir.c_str(), 1);

        std::string error;
        for (int i = 0; i < 8; ++i) {
            dana::state::session_record session;
            session.id           = "sess_wide_" + std::to_string(i);
            session.kind         = "tui";
            session.directory    = dir.string();
            session.title        = "Tab session alpha " + std::to_string(i);
            session.time_updated = 100 + i;
            check(dana::state::create_session(session, error), "a wide tab session is created");
        }

        terminal_session term;
        term.set_size(120, 24);
        acp::client client;
        app_options options;
        options.cwd = dir.string();
        app ui(term, client, options);

        // Open all eight sessions as tabs.
        for (int i = 0; i < 8; ++i) {
            ui.handle_key(ctrl(U'o'));
            for (int down = 0; down < i; ++down) {
                ui.handle_key(special(key_kind::down));
            }
            ui.handle_key(special(key_kind::enter));
        }

        // Render once so the strip window settles on the newest tab, then move
        // the active tab left so the window has to show an overflow arrow.

        auto [line, row] = render_tab_line(ui, 120, 24);
        for (int i = 0; i < 3; ++i) {
            key_event next;
            next.kind = key_kind::tab;
            next.mods = mod_ctrl;
            ui.handle_key(next);
        }
        std::tie(line, row) = render_tab_line(ui, 120, 24);

        // The strip must stay on one line: the right overflow arrow is part of
        // the painted bar, not wrapped onto the next row.
        check(line.find("›") != std::string::npos, "the tab strip keeps its overflow arrow on one line");
        check(line.find("│") == std::string::npos, "tabs are not separated by vertical bars");
        check(line.find('+') != std::string::npos, "the tab strip keeps its new-tab button");

        // Hover the last visible tab to reveal its close button.
        std::size_t const last_label = line.rfind("Tab session alpha");
        check(last_label != std::string::npos, "the last visible tab label is painted");
        int hover_column = 0;
        if (last_label != std::string::npos) {
            for (char32_t const cp : decode_utf8(line.substr(0, last_label))) {
                hover_column += codepoint_width(cp);
            }
        }
        ui.handle_key(mouse(hover_column + 1, row, false, true, /*button=*/3));
        std::tie(line, row)          = render_tab_line(ui, 120, 24);
        std::size_t const close_byte = line.rfind("×");
        check(close_byte != std::string::npos, "the hovered tab shows its close button");
        if (close_byte != std::string::npos) {
            int column = 0;
            for (char32_t const cp : decode_utf8(line.substr(0, close_byte))) {
                column += codepoint_width(cp);
            }

            // The label between the previous separator and the close glyph.
            std::string const label = tab_label_before(line, close_byte);

            // A drag (motion with the button held) over the close glyph must not
            // close anything; only a real press does.
            ui.handle_key(mouse(column, row, true, true));
            std::tie(line, row) = render_tab_line(ui, 120, 24);
            check(line.find(label) != std::string::npos, "dragging over a close button does not close the tab");

            ui.handle_key(mouse(column, row, true, false));
            ui.handle_key(mouse(0, row + 1, false, true, /*button=*/3));
            std::tie(line, row) = render_tab_line(ui, 120, 24);
            check(!label.empty() && line.find(label) == std::string::npos,
                  "closing the last visible tab works after scrolling");
        }

        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    void test_double_press_closes_one_tab() {
        auto const dir = scratch();
        ::setenv("PROMPT_STATE_DIR", dir.c_str(), 1);

        std::string error;
        char const* titles[] = {"Alpha tab", "Bravo tab", "Charlie tab"};
        for (int i = 0; i < 3; ++i) {
            dana::state::session_record session;
            session.id           = "sess_double_" + std::to_string(i);
            session.kind         = "tui";
            session.directory    = dir.string();
            session.title        = titles[i];
            session.time_updated = 100 + i;
            check(dana::state::create_session(session, error), "a double-press session is created");
        }

        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = dir.string();
        app ui(term, client, options);

        for (int i = 0; i < 3; ++i) {
            ui.handle_key(ctrl(U'o'));
            for (int down = 0; down < i; ++down) {
                ui.handle_key(special(key_kind::down));
            }
            ui.handle_key(special(key_kind::enter));
        }

        auto const [line, row] = render_tab_line(ui, 80, 24);
        check(line.find("Alpha tab") != std::string::npos && line.find("Bravo tab") != std::string::npos &&
                line.find("Charlie tab") != std::string::npos,
              "the open tabs are painted");
        ui.handle_key(mouse(2, row, false, true, /*button=*/3));
        auto const [hovered, hovered_row] = render_tab_line(ui, 80, 24);
        (void) hovered_row;
        std::size_t const first_close = hovered.find("×");
        check(first_close != std::string::npos, "hovering a tab exposes its close button");

        if (first_close != std::string::npos) {
            std::string const first_label = tab_label_before(hovered, first_close);
            check(!first_label.empty(), "the hovered tab's label is found");
            std::string other_label;
            for (char const* title : {"Alpha tab", "Bravo tab", "Charlie tab"}) {
                if (first_label != title && hovered.find(title) != std::string::npos) {
                    other_label = title;
                    break;
                }
            }

            int column = 0;
            for (char32_t const cp : decode_utf8(hovered.substr(0, first_close))) {
                column += codepoint_width(cp);
            }

            // Two presses in one read must not use the stale hit boxes twice.
            ui.handle_key(mouse(column, row, true, false));
            ui.handle_key(mouse(column, row, true, false));

            ui.handle_key(mouse(0, row + 1, false, true, /*button=*/3));
            auto const [after, after_row] = render_tab_line(ui, 80, 24);
            (void) after_row;
            check(!first_label.empty() && after.find(first_label) == std::string::npos, "the clicked tab is closed");
            check(!other_label.empty() && after.find(other_label) != std::string::npos,
                  "a double press closes only one tab");
        }

        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    void test_single_tab_transcript_starts_at_top() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd   = "/tmp";
        options.agent = ""; // no header badge: the header is empty

        app         ui(term, client, options);
        std::string text;
        for (int index = 0; index < 40; ++index) {
            text += "Dana TUI line " + std::to_string(index) + "\n";
        }
        acp::update update;
        update.kind = "chain_output";
        update.text = text;
        ui.on_update(update);

        screen frame(80, 24);
        int    cursor_x       = 0;
        int    cursor_y       = 0;
        bool   cursor_visible = false;
        ui.render(frame, cursor_x, cursor_y, cursor_visible); // establish max_scroll_

        key_event home;
        home.kind = key_kind::home;
        home.mods = mod_ctrl;
        ui.handle_key(home);

        ui.render(frame, cursor_x, cursor_y, cursor_visible);
        std::string const rendered = frame.to_text();
        auto const        row      = rendered.find("Dana TUI");
        check(row != std::string::npos, "the transcript is rendered");
        if (row != std::string::npos) {
            int const line_index =
              static_cast<int>(std::count(rendered.begin(), rendered.begin() + static_cast<std::ptrdiff_t>(row), '\n'));
            check(line_index <= 2, "a single-tab transcript starts at the top, not in the middle");
        }
    }

    void test_chain_history_shows_turn_deltas() {
        auto const dir = scratch();
        ::setenv("PROMPT_STATE_DIR", dir.c_str(), 1);

        std::string                 error;
        dana::state::session_record session;
        session.id        = "sess_chain_history";
        session.kind      = "tui";
        session.directory = dir.string();
        session.title     = "Chain history";
        session.provider  = "";
        check(dana::state::create_session(session, error), "the chain session is created");

        // Old-style records: every assistant row holds the cumulative context.
        std::vector<dana::state::message_record> messages;
        auto const                               add = [&](std::string role, std::string text) {
            dana::state::message_record message;
            message.id         = "sess_chain_history-m" + std::to_string(messages.size());
            message.session_id = "sess_chain_history";
            message.role       = std::move(role);
            message.seq        = static_cast<std::int64_t>(messages.size());
            message.data =
              nlohmann::json{
                {
                 "text", std::move(text),
                 },
            }
                .dump();
            messages.push_back(std::move(message));
        };
        add("user", ".list");
        add("assistant", "Prompt\tDescription\nrow1\trow2\nrow3\trow4\n");
        add("user", ".note hello");
        add("assistant", "Prompt\tDescription\nrow1\trow2\nrow3\trow4\nhello\n");
        add("user", ".cli echo hi");
        add("assistant", "Prompt\tDescription\nrow1\trow2\nrow3\trow4\nhello\nhi\n");
        check(dana::state::replace_messages("sess_chain_history", messages, error), "the chain history is stored");

        terminal_session term;
        term.set_size(100, 40);
        acp::client client;
        app_options options;
        options.cwd = dir.string();
        app ui(term, client, options);

        ui.handle_key(ctrl(U'o'));
        ui.handle_key(special(key_kind::enter));

        screen frame(100, 40);
        int    cursor_x       = 0;
        int    cursor_y       = 0;
        bool   cursor_visible = false;
        ui.render(frame, cursor_x, cursor_y, cursor_visible);
        std::string const text = frame.to_text();

        check(text.find("Prompt") != std::string::npos, "the .list output is rendered as a table");
        check(count_occurrences(text, "row1") == 1, "the cumulative context is shown only once");
        check(count_occurrences(text, "hello") == 1, "a note is not echoed back as assistant output");
        check(text.find(".note") == std::string::npos, "stored notes are shown without the .note wrapper");
        check(text.find("hi") != std::string::npos, "the later .cli output is visible");

        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    void test_timeline_restores_tool_calls_and_edits() {
        auto const dir = scratch();
        ::setenv("PROMPT_STATE_DIR", dir.c_str(), 1);

        std::string                 error;
        dana::state::session_record session;
        session.id            = "sess_timeline";
        session.kind          = "tui";
        session.directory     = dir.string();
        session.title         = "Timeline session";
        session.provider      = "openai";
        session.model         = "gpt-4o";
        session.tokens_input  = 1100;
        session.tokens_output = 100;
        session.metadata =
          nlohmann::json{
            {"tokens_total", 1200},
            {"context_tokens", 12'000},
            {"context_limit", 32'000},
            {
             "timeline", nlohmann::json::array({
                {{"kind", "user"}, {"text", "fix the bug"}},
                {{"kind", "thought"}, {"id", "t1"}, {"text", "hidden reasoning"}},
                {
                  {"kind", "tool"},
                  {"id", "c1"},
                  {"title", "edit src/main.cpp"},
                  {"name", "edit"},
                  {"status", "completed"},
                  {"agent", "build"},
                  {"durationMs", 300},
                  {"detail", "--- a/src/main.cpp\n+++ b/src/main.cpp\n"},
                },
                {
                  {"kind", "assistant"},
                  {"id", "m1"},
                  {"text", "done"},
                  {"agent", "build"},
                  {"model", "gpt-4o"},
                  {"durationMs", 2400},
                  {"usage", {{"promptTokens", 1100}, {"completionTokens", 100}, {"totalTokens", 1200}}},
                },
              }),
             },
        }
            .dump();
        check(dana::state::create_session(session, error), "the timeline session is created");

        terminal_session term;
        term.set_size(100, 30);
        acp::client client;
        app_options options;
        options.cwd      = dir.string();
        options.provider = "openai";
        app ui(term, client, options);

        ui.handle_key(ctrl(U'o'));
        ui.handle_key(special(key_kind::enter));
        std::string const text = render_text_sized(ui, 100, 30);
        check(text.find("fix the bug") != std::string::npos, "the stored user message is restored");
        check(text.find("edit src/main.cpp") != std::string::npos, "the stored tool call is restored");
        check(text.find("exit 0") != std::string::npos, "the stored tool exit code is restored");
        check(text.find("--- a/src/main.cpp") == std::string::npos, "stored tool detail starts folded");
        check(text.find("done") != std::string::npos, "the stored assistant reply is restored");
        check(text.find("hidden reasoning") == std::string::npos, "stored thoughts start folded");
        check(text.find("Build · gpt-4o · 2.4s · 1.2k tok (1.1k in · 100 out)") != std::string::npos,
              "the restored assistant reply keeps its footer metadata");
        check(text.find("Build · 0.3s") != std::string::npos, "the restored tool call keeps its footer metadata");
        int const tool_row = row_of(text, "edit src/main.cpp");
        check(tool_row >= 0, "the restored tool header row is found");
        ui.handle_key(mouse(5, tool_row, true, false));
        ui.handle_key(mouse(5, tool_row, false, false));
        std::string const expanded = render_text_sized(ui, 100, 30);
        check(expanded.find("--- a/src/main.cpp") != std::string::npos, "clicking restores the stored edit detail");
        check(text.find("openai/gpt-4o") != std::string::npos, "the restored session model is shown in the status bar");
        check(text.find("1.2k tok · 38% ctx") != std::string::npos,
              "the restored session token usage is shown in the status bar");

        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    void test_shift_tab_cycles_agents() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd   = "/tmp";
        options.agent = "build";

        app ui(term, client, options);

        // The seeded registry starts on the requested agent.
        check(render_text(ui).find("Build") != std::string::npos, "the header shows the active agent, capitalized");

        // Shift+Tab arrives as a bare `backtab` (no Ctrl), so it cycles forward
        // through the seeded order: build -> plain -> plan -> build.
        ui.handle_key(special(key_kind::backtab));
        check(render_text(ui).find("Plain") != std::string::npos, "Shift+Tab moves to the next agent");

        ui.handle_key(special(key_kind::backtab));
        check(render_text(ui).find("Plan") != std::string::npos, "Shift+Tab keeps cycling");

        ui.handle_key(special(key_kind::backtab));
        check(render_text(ui).find("Build") != std::string::npos, "the agent cycle wraps around");

        // An agent prompt in chain mode reports its effective agent; the TUI
        // applies it locally instead of calling session/set_agent back.
        acp::update changed;
        changed.kind  = "agent_changed";
        changed.agent = "plan";
        ui.on_update(changed);
        check(render_text(ui).find("Plan") != std::string::npos,
              "an engine agent change updates the active agent badge");
    }

    void test_agent_colors_are_unique_and_survive_overflow() {
        terminal_session term;
        term.set_size(120, 24);
        acp::client client;
        app_options options;
        options.cwd      = "/tmp";
        options.agent    = "build";
        options.provider = ""; // chain mode: badge lives in the status bar only

        app ui(term, client, options);

        auto const badge_color = [&] {
            screen frame(120, 24);
            int    cursor_x       = 0;
            int    cursor_y       = 0;
            bool   cursor_visible = false;
            ui.render(frame, cursor_x, cursor_y, cursor_visible);
            return frame.at(3, 22).st.fg;
        };
        auto const composer_bar_color = [&] {
            screen frame(120, 24);
            int    cursor_x       = 0;
            int    cursor_y       = 0;
            bool   cursor_visible = false;
            ui.render(frame, cursor_x, cursor_y, cursor_visible);
            return frame.at(0, 19).st.fg;
        };
        auto const status_bar_color = [&] {
            screen frame(120, 24);
            int    cursor_x       = 0;
            int    cursor_y       = 0;
            bool   cursor_visible = false;
            ui.render(frame, cursor_x, cursor_y, cursor_visible);
            return frame.at(0, 22).st.fg;
        };

        std::vector<color> seen;
        for (int i = 0; i < 3; ++i) {
            color const value = badge_color();
            check(std::ranges::find(seen, value) == seen.end(), "each agent has a unique badge color");
            check(composer_bar_color() == value, "the composer accent bar uses the active agent color");
            check(status_bar_color() == value, "the status bar accent bar uses the active agent color");
            seen.push_back(value);
            ui.handle_key(special(key_kind::backtab));
        }

        // A long cwd overflows the status row; clipping must keep the badge
        // color instead of flattening the whole line to dim text.
        terminal_session narrow_term;
        narrow_term.set_size(60, 24);
        app_options narrow_options;
        narrow_options.cwd      = "/tmp/very-long-directory-name-for-overflow-testing/another-long-component";
        narrow_options.agent    = "build";
        narrow_options.provider = "";
        app    narrow_ui(narrow_term, client, narrow_options);
        screen narrow_frame(60, 24);
        int    cursor_x       = 0;
        int    cursor_y       = 0;
        bool   cursor_visible = false;
        narrow_ui.render(narrow_frame, cursor_x, cursor_y, cursor_visible);
        check(narrow_frame.at(3, 22).ch == U'B', "the badge stays visible when the status row overflows");
        check(narrow_frame.at(3, 22).st.fg == seen.front(),
              "the badge keeps its agent color when the status row overflows");
        check(narrow_frame.at(3, 22).st.fg == badge_color(),
              "the overflowing status row uses the same badge color as the wide one");
    }

    void test_status_bar_is_a_block_without_duplicates() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd      = "/tmp";
        options.agent    = "build";
        options.provider = ""; // chain mode: no provider/model line

        app               ui(term, client, options);
        std::string const text = render_text(ui);

        check(text.find("Chain Mode") == std::string::npos, "the status bar no longer says Chain Mode");
        check(text.find("agent: ") == std::string::npos, "the status bar does not duplicate the agent badge");
        check(text.find("Build · ") != std::string::npos, "the status bar uses compact separators");
        check(text.find("  ·  ") == std::string::npos, "the status bar does not pad separators with double spaces");

        // The status bar is painted as a chat block: the accent bar appears on
        // the last three rows (blank padding, content, blank padding).
        std::vector<std::string> lines;
        std::size_t              start = 0;
        while (start <= text.size()) {
            auto const        end  = text.find('\n', start);
            std::string const line = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
            lines.push_back(line);
            start = end == std::string::npos ? std::string::npos : end + 1;
        }
        // `to_text()` terminates every row with '\n', leaving one empty tail.
        if (!lines.empty() && lines.back().empty()) {
            lines.pop_back();
        }
        int const rows = static_cast<int>(lines.size());
        check(rows >= 3, "the frame has enough rows for the status block");
        if (rows >= 3) {
            check(lines[static_cast<std::size_t>(rows - 3)].find("▌") != std::string::npos,
                  "the status block has a top padding bar line");
            check(lines[static_cast<std::size_t>(rows - 2)].find("▌") != std::string::npos,
                  "the status content has an accent bar");
            check(lines[static_cast<std::size_t>(rows - 1)].find("▌") != std::string::npos,
                  "the status block has a bottom padding bar line");
        }
    }

    void test_closing_last_tab_clears_instead_of_quitting() {
        auto const dir = scratch();
        ::setenv("PROMPT_STATE_DIR", dir.c_str(), 1);

        std::string                 error;
        dana::state::session_record session;
        session.id           = "sess_last_tab";
        session.kind         = "tui";
        session.directory    = dir.string();
        session.title        = "Only tab";
        session.time_updated = 100;
        check(dana::state::create_session(session, error), "the only session is created");

        dana::state::message_record message;
        message.id         = "sess_last_tab-m0";
        message.session_id = "sess_last_tab";
        message.role       = "user";
        message.seq        = 0;
        message.data       = R"({"text":"old work"})";
        check(dana::state::replace_messages("sess_last_tab", {message}, error), "the session has work");

        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = dir.string();
        app ui(term, client, options);

        // Open the session as the only tab through the sessions overlay.
        ui.handle_key(ctrl(U'o'));
        ui.handle_key(special(key_kind::enter));
        check(!ui.should_quit(), "opening a tab does not quit");
        check(render_text(ui).find("old work") != std::string::npos, "the stored work is shown");
        ui.handle_key(ctrl(U'w'));
        check(!ui.should_quit(), "closing the last tab keeps the TUI open");
        std::string const cleared = render_text(ui);
        check(cleared.find("old work") == std::string::npos, "closing the last tab clears the transcript");
        check(cleared.find("Only tab") == std::string::npos, "closing the last tab clears the title");
        check(!dana::state::load_session("sess_last_tab", error),
              "closing the last tab removes the stored session so a restart stays clean");

        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    void test_ctrl_tab_cycles_tabs() {
        auto const dir = scratch();
        ::setenv("PROMPT_STATE_DIR", dir.c_str(), 1);

        std::string error;
        for (int i = 0; i < 2; ++i) {
            dana::state::session_record session;
            session.id           = "sess_cycle_" + std::to_string(i);
            session.kind         = "tui";
            session.directory    = dir.string();
            session.title        = "Cycle tab " + std::to_string(i);
            session.time_updated = 100 + i;
            check(dana::state::create_session(session, error), "a cycle session is created");
        }

        terminal_session term;
        term.set_size(100, 24);
        acp::client client;
        app_options options;
        options.cwd = dir.string();
        app ui(term, client, options);

        for (int i = 0; i < 2; ++i) {
            ui.handle_key(ctrl(U'o'));
            for (int down = 0; down < i; ++down) {
                ui.handle_key(special(key_kind::down));
            }
            ui.handle_key(special(key_kind::enter));
        }

        key_decoder decoder;
        check(render_text(ui).find("Cycle tab 1") != std::string::npos, "the second opened tab is active");
        for (auto const& event : decoder.feed("\x1b[9;5u")) {
            ui.handle_key(event);
        }
        check(render_text(ui).find("Cycle tab 0") != std::string::npos, "Ctrl+Tab moves to the next tab");
        for (auto const& event : decoder.feed("\x1b[9;6u")) {
            ui.handle_key(event);
        }
        check(render_text(ui).find("Cycle tab 1") != std::string::npos, "Ctrl+Shift+Tab moves to the previous tab");

        ui.handle_key(ctrl(U'p'));
        check(render_text(ui).find("Commands") != std::string::npos, "Ctrl+P opens the palette");
        for (auto const& event : decoder.feed("\x1b[27;5;9~")) {
            ui.handle_key(event);
        }
        std::string const after = render_text(ui);
        check(after.find("Cycle tab 0") != std::string::npos,
              "modifyOtherKeys Ctrl+Tab switches tabs even with the palette open");
        check(after.find("Commands") == std::string::npos, "switching tabs closes the palette");

        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    void test_ctrl_c_clears_input_then_quits() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";
        app ui(term, client, options);

        type_text(ui, "draft prompt");
        ui.handle_key(ctrl(U'c'));
        check(!ui.should_quit(), "Ctrl+C with input clears instead of quitting");
        check(render_text(ui).find("draft prompt") == std::string::npos, "Ctrl+C clears the composer");
        ui.handle_key(ctrl(U'c'));
        check(ui.should_quit(), "Ctrl+C on an empty composer quits");
    }

    void test_double_escape_does_not_quit() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";
        app ui(term, client, options);

        ui.handle_key(special(key_kind::escape));
        ui.handle_key(special(key_kind::escape));
        check(!ui.should_quit(), "double Esc interrupts rather than quitting");
    }

    void test_empty_conversation_hint_and_status_bar() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd      = "/tmp";
        options.provider = "";
        app ui(term, client, options);

        std::string const empty = render_text(ui);
        // check(empty.find("Ctrl+P commands · Ctrl+C clear/cancel") != std::string::npos,
        //       "the hint is shown when the conversation is empty");

        // The hint lives above the composer, not inside the status block.
        std::vector<std::string> lines;
        std::size_t              start = 0;
        while (start <= empty.size()) {
            auto const        end  = empty.find('\n', start);
            std::string const line = empty.substr(start, end == std::string::npos ? std::string::npos : end - start);
            lines.push_back(line);
            start = end == std::string::npos ? std::string::npos : end + 1;
        }
        if (!lines.empty() && lines.back().empty()) {
            lines.pop_back();
        }
        bool status_has_hint = false;
        for (std::size_t i = lines.size() > 3 ? lines.size() - 3 : 0; i < lines.size(); ++i) {
            if (lines.at(i).find("Ctrl+P commands") != std::string::npos) {
                status_has_hint = true;
            }
        }
        check(!status_has_hint, "the status bar no longer carries permanent key hints");

        ui.on_update(chunk("hello", "m1"));
        check(render_text(ui).find("Ctrl+P commands") == std::string::npos,
              "the hint disappears once the conversation has content");
    }

    void test_response_footer_renders_metadata() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd      = "/tmp";
        options.provider = "openai";
        app ui(term, client, options);

        ui.on_update(chunk("answer", "m1"));
        acp::update meta;
        meta.kind        = "message_meta";
        meta.message_id  = "m1";
        meta.agent       = "build";
        meta.model       = "gpt-4o";
        meta.duration_ms = 2400;
        meta.usage       = acp::token_usage{.prompt_tokens = 1100, .completion_tokens = 100, .total_tokens = 1200};
        ui.on_update(meta);

        std::string text = render_text(ui);
        check(text.find("Build · gpt-4o · 2.4s · 1.2k tok (1.1k in · 100 out)") != std::string::npos,
              "an assistant response shows agent, model, duration and tokens");

        acp::update tool;
        tool.kind         = "tool_call_update";
        tool.tool_call_id = "t1";
        tool.title        = "read file";
        tool.status       = "completed";
        tool.agent        = "build";
        tool.duration_ms  = 300;
        ui.on_update(tool);

        text = render_text(ui);
        check(text.find("Build · 0.3s") != std::string::npos, "a tool response shows agent and duration");
    }

    void test_session_usage_updates_status_bar() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd      = "/tmp";
        options.provider = "";
        app ui(term, client, options);

        acp::update usage;
        usage.kind           = "session_usage";
        usage.model          = "deepseek-v4.1-flash";
        usage.input_tokens   = 1100;
        usage.output_tokens  = 100;
        usage.total_tokens   = 1200;
        usage.context_tokens = 12'000;
        usage.context_limit  = 32'000;
        ui.on_update(usage);
        std::string text = render_text(ui);
        check(text.find("deepseek-v4.1-flash") != std::string::npos,
              "the status bar shows the resolved model in chain mode");
        check(text.find("1.2k tok · 38% ctx") != std::string::npos,
              "the status bar shows cumulative tokens and context percentage");

        usage.context_limit = 0;
        ui.on_update(usage);
        text = render_text(ui);
        check(text.find("1.2k tok") != std::string::npos, "the status bar keeps cumulative tokens");
        check(text.find("% ctx") == std::string::npos, "the percentage is omitted when the context window is unknown");
    }

    void test_shared_list_overlay_navigation_and_rendering() {
        detail::list_state            state;
        std::vector<detail::list_row> rows{
          {"one", "first"},
          {"two", "second"},
          {"three", "third", false},
          {"four", "fourth"},
        };
        key_event const down      = special(key_kind::down);
        key_event const up        = special(key_kind::up);
        key_event const page_down = special(key_kind::page_down);
        key_event const page_up   = special(key_kind::page_up);

        check(detail::list_navigate(down, 4, state, detail::list_selection::single), "down is handled");
        check(state.index == 1, "down moves the selection");
        for (int i = 0; i < 10; ++i) {
            (void) detail::list_navigate(down, 4, state, detail::list_selection::single);
        }
        check(state.index == 3, "selection clamps at the last row");
        for (int i = 0; i < 10; ++i) {
            (void) detail::list_navigate(up, 4, state, detail::list_selection::single);
        }
        check(state.index == 0, "selection clamps at the first row");
        state.visible = 2;
        (void) detail::list_navigate(page_down, 4, state, detail::list_selection::single);
        check(state.index == 2, "page down moves by the visible page");
        (void) detail::list_navigate(page_down, 4, state, detail::list_selection::single);
        check(state.index == 3, "page down clamps to the last row");

        detail::list_state scroll_state;
        scroll_state.visible = 2;
        (void) detail::list_navigate(page_down, 10, scroll_state, detail::list_selection::none);
        check(scroll_state.scroll == 2, "selection none scrolls by a page");
        for (int i = 0; i < 20; ++i) {
            (void) detail::list_navigate(page_down, 10, scroll_state, detail::list_selection::none);
        }
        check(scroll_state.scroll == 8, "scroll clamps to the last page");
        for (int i = 0; i < 20; ++i) {
            (void) detail::list_navigate(page_up, 10, scroll_state, detail::list_selection::none);
        }
        check(scroll_state.scroll == 0, "scroll clamps at the top");

        detail::list_state   render_state;
        detail::list_overlay options;
        options.title       = "Demo";
        options.footer      = "hint";
        options.rows        = rows;
        options.state       = &render_state;
        options.panel_width = 40;
        screen      frame(80, 24);
        theme const th   = make_theme("midnight");
        rect const  area = detail::paint_list_overlay(frame, 80, 24, options, th);
        check(area.h == 4 + 1 + 4, "list overlay height fits rows plus chrome and footer");
        check(area.x > 0 && area.y > 0, "centered overlay has margins");
        std::string const text = frame.to_text();
        check(text.find("Demo") != std::string::npos, "the overlay title is painted");
        check(text.find("▌ one") != std::string::npos, "the selected row has a marker");
        check(text.find("1–4 of 4") == std::string::npos, "the counter is hidden when all rows fit");

        render_state.index = 2;
        screen disabled_frame(80, 24);
        (void) detail::paint_list_overlay(disabled_frame, 80, 24, options, th);
        std::string const disabled_text = disabled_frame.to_text();
        check(disabled_text.find("▌ three") == std::string::npos, "a disabled row is not marked as selected");
        check(disabled_text.find("three") != std::string::npos, "a disabled row is still listed");

        std::vector<detail::list_row> many_rows;
        for (int i = 0; i < 10; ++i) {
            many_rows.emplace_back("row " + std::to_string(i), "hint");
        }
        detail::list_state   many_state;
        detail::list_overlay many_options;
        many_options.title       = "Many";
        many_options.footer      = "hint";
        many_options.rows        = many_rows;
        many_options.state       = &many_state;
        many_options.panel_width = 40;
        screen     small(80, 12);
        rect const small_area = detail::paint_list_overlay(small, 80, 12, many_options, th);
        check(small_area.h == 8, "the overlay height is capped to the terminal height");
        std::string const many_text = small.to_text();
        check(many_text.find("1–3 of 10") != std::string::npos, "overflowing lists show a page counter");

        detail::list_state   anchor_state;
        detail::list_overlay anchor_options;
        anchor_options.title       = "Menu";
        anchor_options.rows        = rows;
        anchor_options.state       = &anchor_state;
        anchor_options.panel_width = 20;
        anchor_options.anchor_x    = 5;
        anchor_options.anchor_y    = 6;
        anchor_options.placement   = detail::list_placement::anchored;
        anchor_options.show_footer = false;
        screen     anchored(80, 24);
        rect const anchored_area = detail::paint_list_overlay(anchored, 80, 24, anchor_options, th);
        check(anchored_area.x == 5 && anchored_area.y == 6, "anchored overlays start at the anchor");
    }

    void test_sessions_overlay_scrolls_and_clamps() {
        auto const dir = scratch();
        ::setenv("PROMPT_STATE_DIR", dir.c_str(), 1);

        std::string error;
        for (int i = 0; i < 30; ++i) {
            dana::state::session_record session;
            session.id           = std::format("sess_scroll_{:02}", i);
            session.kind         = "tui";
            session.directory    = dir.string();
            session.title        = std::format("Session {:02}", i);
            session.time_created = 100 + i;
            session.time_updated = 100 + i;
            check(dana::state::create_session(session, error), "a scrollable session is created");
        }

        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = dir.string();

        app ui(term, client, options);
        ui.handle_key(ctrl(U'o'));
        std::string const first = render_text_sized(ui, 80, 24);
        check(first.find("Sessions") != std::string::npos, "Ctrl+O opens the sessions overlay");
        check(first.find("1–") != std::string::npos, "the sessions list starts at the first page");
        check(first.find(" of 30") != std::string::npos, "the sessions list shows a scroll counter");

        for (int i = 0; i < 50; ++i) {
            ui.handle_key(special(key_kind::down));
        }
        std::string const scrolled = render_text_sized(ui, 80, 24);
        check(scrolled.find("1–") == std::string::npos, "the sessions list scrolls past the first page");
        check(scrolled.find(" of 30") != std::string::npos, "the sessions counter stays visible while scrolling");
        check(scrolled.find("Session 00") != std::string::npos, "the oldest session is visible at the end of the list");

        for (int i = 0; i < 100; ++i) {
            ui.handle_key(special(key_kind::up));
        }
        std::string const top = render_text_sized(ui, 80, 24);
        check(top.find("1–") != std::string::npos, "the sessions selection clamps at the top");

        std::string const tall    = render_text_sized(ui, 80, 40);
        int const         short_h = row_of(first, "└") - row_of(first, "┌") + 1;
        int const         tall_h  = row_of(tall, "└") - row_of(tall, "┌") + 1;
        check(tall_h > short_h, "the sessions overlay grows with the terminal height");

        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    void test_history_overlay_scrolls_and_clamps() {
        auto const dir = scratch();
        ::setenv("PROMPT_STATE_DIR", dir.c_str(), 1);

        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = dir.string();

        app ui(term, client, options);
        for (int i = 0; i < 30; ++i) {
            type_text(ui, std::format("cmd {:02}", i));
            ui.handle_key(special(key_kind::enter));
        }
        ui.handle_key(ctrl_key(U'l'));
        ui.handle_key(ctrl_key(U'r'));
        std::string const first = render_text_sized(ui, 80, 24);
        check(first.find("History") != std::string::npos, "Ctrl+R opens the history overlay");
        check(first.find("1–") != std::string::npos, "the history list starts at the first page");
        check(first.find(" of 30") != std::string::npos, "the history list shows a scroll counter");

        for (int i = 0; i < 50; ++i) {
            ui.handle_key(special(key_kind::down));
        }
        std::string const scrolled = render_text_sized(ui, 80, 24);
        check(scrolled.find("1–") == std::string::npos, "the history list scrolls past the first page");
        check(scrolled.find("cmd 00") != std::string::npos, "the oldest history entry is visible at the end");

        for (int i = 0; i < 100; ++i) {
            ui.handle_key(special(key_kind::up));
        }
        std::string const top = render_text_sized(ui, 80, 24);
        check(top.find("1–") != std::string::npos, "the history selection clamps at the top");

        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    void test_help_overlay_scrolls() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app ui(term, client, options);
        ui.handle_key(ctrl(U'p'));
        type_text(ui, "help");
        ui.handle_key(special(key_kind::enter));
        std::string const first = render_text_sized(ui, 80, 24);
        check(first.find("Keys") != std::string::npos, "the help overlay opens");
        check(first.find("Ctrl+P") != std::string::npos, "the help list starts at the first row");
        check(first.find("1–") != std::string::npos, "the help list shows a scroll counter");

        ui.handle_key(special(key_kind::page_down));
        std::string const scrolled = render_text_sized(ui, 80, 24);
        check(scrolled.find("Ctrl+P") == std::string::npos, "page down scrolls the help list");
        check(scrolled.find("close overlay") != std::string::npos, "the last help row is visible after paging down");

        for (int i = 0; i < 100; ++i) {
            ui.handle_key(special(key_kind::up));
        }
        std::string const top = render_text_sized(ui, 80, 24);
        check(top.find("Ctrl+P") != std::string::npos, "the help list clamps at the top");
    }

    void test_turn_picker_scrolls_and_clamps() {
        auto const dir = scratch();
        ::setenv("PROMPT_STATE_DIR", dir.c_str(), 1);

        std::string               error;
        dana::acp::session_record record;
        record.id      = "sess_turns_scroll";
        record.kind    = "tui";
        record.cwd     = dir;
        record.title   = "Turn scroll test";
        record.created = 100;
        record.updated = 100;
        for (int i = 0; i < 30; ++i) {
            std::string const text = std::format("turn {:02}", i);
            dana::acp::append_turn_boundary(record, text);
            record.history.push_back(nlohmann::json{
              {"role", "user"},
              {"text",   text}
            });
            record.history.push_back(nlohmann::json{
              {"role",      "assistant"},
              {"text", "answer " + text}
            });
            record.timeline.push_back(nlohmann::json{
              {"kind", "user"},
              {"text",   text}
            });
            record.timeline.push_back(nlohmann::json{
              {"kind",      "assistant"},
              {"text", "answer " + text}
            });
        }
        check(dana::acp::save(record, error), "the scrollable turn session is saved");

        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = dir.string();
        app ui(term, client, options);

        ui.handle_key(ctrl(U'o'));
        ui.handle_key(special(key_kind::enter));
        ui.handle_key(ctrl(U'p'));
        type_text(ui, "revert");
        ui.handle_key(special(key_kind::enter));
        std::string const first = render_text_sized(ui, 80, 24);
        check(first.find("Revert to turn") != std::string::npos, "the revert picker opens");
        check(first.find(" of 30") != std::string::npos, "the turn picker shows a scroll counter");
        check(first.find("1–") == std::string::npos, "the turn picker starts at the last turn");

        for (int i = 0; i < 100; ++i) {
            ui.handle_key(special(key_kind::up));
        }
        std::string const top = render_text_sized(ui, 80, 24);
        check(top.find("1–") != std::string::npos, "the turn picker clamps at the first turn");
        check(top.find("turn 00") != std::string::npos, "the first turn is visible at the top");

        for (int i = 0; i < 100; ++i) {
            ui.handle_key(special(key_kind::down));
        }
        std::string const bottom = render_text_sized(ui, 80, 24);
        check(bottom.find("1–") == std::string::npos, "the turn picker scrolls past the first page");
        check(bottom.find("turn 29") != std::string::npos, "the last turn is visible at the bottom");

        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    void test_context_menu_click_maps_to_row() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update update;
        update.kind = "chain_output";
        update.text = "hello world\nsecond line\n";
        ui.on_update(update);
        (void) render_text(ui);

        ui.handle_key(mouse(20, 1, true, false, /*button=*/2));
        std::string const menu               = render_text(ui);
        int const         copy_selection_row = row_of(menu, "Copy selection");
        int const         copy_all_row       = row_of(menu, "Copy all");
        check(copy_selection_row >= 0 && copy_all_row >= 0, "the context menu lists its items");

        ui.handle_key(mouse(25, copy_selection_row, true, false));
        std::string const after_disabled = render_text(ui);
        check(after_disabled.find("Copy selection") != std::string::npos,
              "clicking a disabled item keeps the menu open");

        ui.handle_key(mouse(25, copy_all_row, true, false));
        std::string const after_enabled = render_text(ui);
        check(after_enabled.find("Copy selection") == std::string::npos,
              "clicking an enabled item activates it and closes the menu");
    }

    void test_themes_preview_live_and_revert() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd   = "/tmp";
        options.theme = "midnight";

        app  ui(term, client, options);
        auto background = [&ui] {
            screen frame(80, 24);
            int    cursor_x       = 0;
            int    cursor_y       = 0;
            bool   cursor_visible = false;
            ui.render(frame, cursor_x, cursor_y, cursor_visible);
            return frame.at(0, 0).st.bg;
        };

        check(all_themes().size() >= 4, "multiple themes are available");
        check(background() == make_theme("midnight").bg, "--theme selects the starting theme");

        for (char32_t const ch : {U'/', U't', U'h', U'e', U'm', U'e'}) {
            ui.handle_key(character(ch));
        }
        ui.handle_key(special(key_kind::enter));
        ui.handle_key(special(key_kind::enter));
        check(render_text(ui).find("Theme") != std::string::npos, "/theme opens the theme overlay");

        ui.handle_key(special(key_kind::down));
        check(background() == make_theme("light").bg, "moving in the theme list previews live");

        for (int i = 0; i < 20; ++i) {
            ui.handle_key(special(key_kind::down));
        }
        check(background() == make_theme(all_themes().back().name).bg, "theme selection clamps at the last theme");
        ui.handle_key(special(key_kind::down));
        check(background() == make_theme(all_themes().back().name).bg,
              "theme selection stays clamped at the last theme");

        ui.handle_key(special(key_kind::escape));
        check(background() == make_theme("midnight").bg, "Esc restores the previous theme");
    }

    void test_component_streaming_merges_by_id() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update thought;
        thought.kind           = "component";
        thought.component_kind = "thinking";
        thought.component_id   = "t1";
        thought.component_data = nlohmann::json{
          {"text", "secret "}
        };
        thought.component_append = true;
        ui.on_update(thought);
        thought.component_data = nlohmann::json{
          {"text", "reasoning\n"}
        };
        ui.on_update(thought);

        std::string text = render_text(ui);
        check(text.find("thinking") != std::string::npos, "a thinking component shows its header");
        check(text.find("secret reasoning") == std::string::npos, "collapsed thinking hides its streamed body");

        ui.handle_key(ctrl(U'e'));
        text = render_text(ui);
        check(text.find("secret reasoning") != std::string::npos, "expanded thinking shows merged chunks");

        acp::update cli_update;
        cli_update.kind           = "component";
        cli_update.component_kind = "cli";
        cli_update.component_id   = "c1";
        cli_update.component_data = nlohmann::json{
          { "text", "line one\n"},
          {"plain",         true}
        };
        cli_update.component_append = true;
        ui.on_update(cli_update);
        cli_update.component_data = nlohmann::json{
          { "text", "line two\n"},
          {"plain",         true}
        };
        ui.on_update(cli_update);
        cli_update.component_data = nlohmann::json{
          {  "text",   ""},
          { "plain", true},
          {"folded", true}
        };
        ui.on_update(cli_update);

        text = render_text(ui);
        check(text.find("line one") != std::string::npos, "a cli component shows its first chunk");
        check(text.find("line two") != std::string::npos, "a cli component appends later chunks by id");
    }

    void test_component_box_and_output_box_render() {
        terminal_session term;
        term.set_size(100, 30);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update box_update;
        box_update.kind           = "component";
        box_update.component_kind = "box";
        box_update.component_data = nlohmann::json{
          {     "dir","vertical"                      },
          {   "title",     "Root"},
          {"children",
           nlohmann::json::array({
           nlohmann::json{
           {"kind", "markdown"},
           {"component", nlohmann::json{{"text", "nested **markdown**"}}},
           },
           nlohmann::json{
           {"kind", "alert"},
           {"component", nlohmann::json{{"level", "warning"}, {"title", "Heads up"}, {"body", "Body text"}}},
           },
           })                    },
        };
        ui.on_update(box_update);

        std::string text = render_text(ui);
        check(text.find("nested markdown") != std::string::npos, "a box renders nested markdown children");
        check(text.find("Heads up") != std::string::npos, "a box renders nested alert titles");
        check(text.find("Body text") != std::string::npos, "a box renders nested alert bodies");

        acp::update output;
        output.kind           = "component";
        output.component_kind = "output_box";
        output.component_id   = "o1";
        output.component_data = nlohmann::json{
          { "text", "row 1\nrow 2\nrow 3\nrow 4\nrow 5\nrow 6\nrow 7\nrow 8\nrow 9\nrow 10\n"},
          {"plain",                                                                      true}
        };
        output.component_append = true;
        ui.on_update(output);
        output.component_data = nlohmann::json{
          {  "text",   ""},
          { "plain", true},
          {"folded", true}
        };
        ui.on_update(output);

        text = render_text(ui);
        check(text.find("row 1") != std::string::npos, "an output_box shows its streamed content");
        check(text.find("more line(s)") != std::string::npos, "a folded output_box collapses to a preview");
    }

    void test_input_component_renders() {
        terminal_session term;
        term.set_size(80, 24);
        acp::client client;
        app_options options;
        options.cwd = "/tmp";

        app         ui(term, client, options);
        acp::update input;
        input.kind           = "component";
        input.component_kind = "input";
        input.component_data = nlohmann::json{
          {       "text", "hello input"},
          {"placeholder",   "type here"}
        };
        ui.on_update(input);

        std::string const text = render_text(ui);
        check(text.find("hello input") != std::string::npos, "an input component renders its text");
    }

} // namespace

int main() {
    test_distinct_messages_stay_in_order();
    test_chunks_with_the_same_id_merge();
    test_cursor_tracks_insertion_point();
    test_shift_enter_inserts_newline();
    test_ctrl_j_inserts_newline();
    test_composer_scrolls_to_keep_cursor_visible();
    test_ctrl_p_from_extended_sequences_opens_palette();
    test_palette_scrolls_and_grows();
    test_slash_autocomplete_filters_and_applies();
    test_slash_command_executes();
    test_dot_autocomplete_lists_tools();
    test_argument_autocomplete_uses_line_engine();
    test_flag_autocomplete_for_a_prompt();
    test_markdown_code_keeps_its_background();
    test_badge_renders_in_transcript();
    test_chain_output_is_visible();
    test_plain_chain_output_keeps_lines_and_drops_legend();
    test_bang_shortcut_expands_in_composer();
    test_list_output_renders_as_table();
    test_numbered_listing_keeps_line_breaks();
    test_thought_folds_and_ctrl_e_toggles();
    test_clicking_a_thought_header_expands_it();
    test_component_streaming_merges_by_id();
    test_component_box_and_output_box_render();
    test_input_component_renders();
    test_tool_detail_folds();
    test_read_file_output_folds_its_body();
    test_file_tags_are_hidden_and_fences_bracket_the_code();
    test_folded_chain_output_collapses_and_expands();
    test_folded_markdown_output_collapses();
    test_tool_names_are_colored_in_composer_and_script();
    test_new_session_placeholder_clears_on_submit();
    test_drag_highlights_transcript_selection();
    test_drag_autoscrolls_at_body_edges();
    test_right_click_opens_selection_menu();
    test_up_recalls_history_with_a_draft();
    test_up_recalls_most_recent_command_first();
    test_word_backspace_in_composer();
    test_ctrl_r_searches_history_fuzzily();
    test_history_ranks_by_usage_count();
    test_history_search_hides_duplicates();
    test_scrolling_requests_full_redraw();
    test_user_message_renders_inline_markdown();
    test_user_message_table_renders();
    test_script_panel_strips_note_and_renders_markdown();
    test_script_panel_keeps_multiline_note_quotes_together();
    test_explicit_note_message_strips_wrapper();
    test_session_preview_uses_stored_title_and_mode();
    test_session_rename_persists();
    test_turn_picker_reverts_and_forks();
    test_context_menu_reverts_and_forks_turns();
    test_tab_bar_scrolls_and_closes();
    test_tab_bar_fits_without_wrapping();
    test_double_press_closes_one_tab();
    test_single_tab_transcript_starts_at_top();
    test_chain_history_shows_turn_deltas();
    test_timeline_restores_tool_calls_and_edits();
    test_shift_tab_cycles_agents();
    test_agent_colors_are_unique_and_survive_overflow();
    test_status_bar_is_a_block_without_duplicates();
    test_closing_last_tab_clears_instead_of_quitting();
    test_ctrl_tab_cycles_tabs();
    test_ctrl_c_clears_input_then_quits();
    test_double_escape_does_not_quit();
    test_empty_conversation_hint_and_status_bar();
    test_response_footer_renders_metadata();
    test_session_usage_updates_status_bar();
    test_shared_list_overlay_navigation_and_rendering();
    test_sessions_overlay_scrolls_and_clamps();
    test_history_overlay_scrolls_and_clamps();
    test_help_overlay_scrolls();
    test_turn_picker_scrolls_and_clamps();
    test_context_menu_click_maps_to_row();
    test_themes_preview_live_and_revert();
    return failures == 0 ? 0 : 1;
}
