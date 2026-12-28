#include "acp/client.hpp"
#include "app/app.hpp"
#include "screen/screen.hpp"
#include "terminal/terminal.hpp"

#include <algorithm>
#include <array>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <poll.h>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace {

    struct cli_options {
        // Empty means chain mode: the composer builds a Dana prompt script and
        // only `.ai.*`/`.chat.*` (or `.reply`) talk to a provider.
        std::string              provider;
        std::string              model;
        std::string              agent = "build";
        std::string              theme;
        std::string              cwd;
        bool                     yes      = false;
        bool                     snapshot = false;
        bool                     selftest = false;
        int                      snap_w   = 100;
        int                      snap_h   = 30;
        std::vector<std::string> provider_args;
    };

    void usage() {
        std::cout << R"(dana-tui — a terminal UI for the Dana agent

Usage:
  dana-tui [options] [-- PROVIDER-ARGS...]

Options:
  --provider NAME     provider to drive (default: chain mode; input is a Dana
                      prompt script and `.ai.*`/`.chat.*`/`.reply` act)
  -m, --model NAME    model passed to the provider
  --agent NAME        agent to start with (default: build; Shift+Tab cycles)
  --theme NAME        color theme (midnight, light, nord, gruvbox, dracula)
  --cwd PATH          working directory for the session (default: cwd)
  --yes               auto-allow policy asks
  --snapshot [WxH]    render a demo frame and exit (default 100x30)
  -h, --help          show this help
  --version           print the version

Keys:
  Ctrl+P palette   Ctrl+N new      Ctrl+O sessions  Ctrl+M model
  Ctrl+Tab next tab  Ctrl+Shift+Tab previous tab  Shift+Tab agent
  Enter send       Alt/Shift+Enter/Ctrl+J newline
  Ctrl+C clear/cancel  Ctrl+D quit  Esc Esc interrupt  PgUp/PgDn scroll
)";
    }

    std::string arg_value(int& index, int argc, char* const* argv, std::string_view flag) {
        if (index + 1 >= argc) {
            std::cerr << "dana-tui: " << flag << " needs a value\n";
            std::exit(2);
        }
        return argv[++index];
    }

    cli_options parse(int argc, char* const* argv) {
        cli_options options;
        char        cwd_buffer[4096];
        if (::getcwd(cwd_buffer, sizeof(cwd_buffer)) != nullptr) {
            options.cwd = cwd_buffer;
        }

        bool forward = false;
        for (int index = 1; index < argc; ++index) {
            std::string_view const argument(argv[index]);
            if (forward) {
                options.provider_args.emplace_back(argument);
                continue;
            }
            if (argument == "--") {
                forward = true;
                continue;
            }
            if (argument == "-h" || argument == "--help") {
                usage();
                std::exit(EXIT_SUCCESS);
            }
            if (argument == "--version") {
                std::cout << "dana-tui " << PROMPT_VERSION << '\n';
                std::exit(EXIT_SUCCESS);
            }
            if (argument == "--provider") {
                options.provider = arg_value(index, argc, argv, argument);
                continue;
            }
            if (argument.starts_with("--provider=")) {
                options.provider = std::string(argument.substr(std::string_view{"--provider="}.size()));
                continue;
            }
            if (argument == "-m" || argument == "--model") {
                options.model = arg_value(index, argc, argv, argument);
                continue;
            }
            if (argument.starts_with("--model=")) {
                options.model = std::string(argument.substr(std::string_view{"--model="}.size()));
                continue;
            }
            if (argument == "--agent") {
                options.agent = arg_value(index, argc, argv, argument);
                continue;
            }
            if (argument.starts_with("--agent=")) {
                options.agent = std::string(argument.substr(std::string_view{"--agent="}.size()));
                continue;
            }
            if (argument == "--theme") {
                options.theme = arg_value(index, argc, argv, argument);
                continue;
            }
            if (argument.starts_with("--theme=")) {
                options.theme = std::string(argument.substr(std::string_view{"--theme="}.size()));
                continue;
            }
            if (argument == "--cwd") {
                options.cwd = arg_value(index, argc, argv, argument);
                continue;
            }
            if (argument.starts_with("--cwd=")) {
                options.cwd = std::string(argument.substr(std::string_view{"--cwd="}.size()));
                continue;
            }
            if (argument == "--yes") {
                options.yes = true;
                continue;
            }
            if (argument == "--selftest") {
                options.selftest = true;
                continue;
            }
            if (argument == "--snapshot") {
                options.snapshot = true;
                if (index + 1 < argc) {
                    std::string_view const next(argv[index + 1]);
                    auto const             x = next.find('x');
                    if (x != std::string_view::npos) {
                        try {
                            options.snap_w = std::stoi(std::string(next.substr(0, x)));
                            options.snap_h = std::stoi(std::string(next.substr(x + 1)));
                            ++index;
                        } catch (std::exception const&) { // NOLINT(bugprone-empty-catch) — not a size
                        }
                    }
                }
                continue;
            }
            options.provider_args.emplace_back(argument);
        }
        return options;
    }

    std::vector<std::string> agent_argv(cli_options const& options) {
        std::vector<std::string> argv{dana::tui::acp::find_prompt_binary(), "--acp-agent"};
        if (options.provider.empty()) {
            argv.emplace_back("--chain");
        } else {
            argv.emplace_back("--provider");
            argv.push_back(options.provider);
        }
        if (options.yes) {
            argv.emplace_back("--yes");
        }
        if (!options.model.empty()) {
            argv.emplace_back("-m");
            argv.push_back(options.model);
        }
        if (!options.agent.empty()) {
            argv.emplace_back("--agent");
            argv.push_back(options.agent);
        }
        for (auto const& argument : options.provider_args) {
            argv.push_back(argument);
        }
        return argv;
    }

    int run_snapshot(cli_options const& options) {
        dana::tui::terminal_session term;
        term.set_size(std::max(20, options.snap_w), std::max(8, options.snap_h));

        dana::tui::acp::client client;
        dana::tui::app_options app_options;
        app_options.provider = options.provider;
        app_options.model    = options.model;
        app_options.agent    = options.agent;
        app_options.theme    = options.theme;
        app_options.cwd      = options.cwd;
        app_options.yes      = options.yes;

        dana::tui::app ui(term, client, app_options);
        ui.seed_demo();

        dana::tui::screen frame(term.width(), term.height());
        int               cursor_x       = 0;
        int               cursor_y       = 0;
        bool              cursor_visible = false;
        ui.render(frame, cursor_x, cursor_y, cursor_visible);
        std::cout << frame.to_text();
        return 0;
    }

    int run_selftest(cli_options const& options) {
        dana::tui::acp::client         client;
        std::vector<std::string> const argv{dana::tui::acp::find_prompt_binary(), "--acp-agent", "--echo"};
        std::string                    error;
        if (!client.spawn(argv, options.cwd, error) || !client.initialize(error)) {
            std::cerr << "selftest: " << error << '\n';
            return 1;
        }

        auto const id = client.new_session(options.cwd, error);
        if (!id) {
            std::cerr << "selftest: " << error << '\n';
            return 1;
        }

        std::string answer;
        std::string reason;
        bool        done = false;
        client.set_on_update([&answer](dana::tui::acp::update const& update) {
            if (update.kind == "agent_message_chunk") {
                answer += update.text;
            }
        });
        client.set_on_prompt_done([&done, &reason](bool ok, std::string const& stop, std::string const& failure) {
            done   = true;
            reason = ok ? stop : failure;
        });

        if (!client.send_prompt(*id, "selftest hello", error)) {
            std::cerr << "selftest: " << error << '\n';
            return 1;
        }
        for (int attempt = 0; attempt < 200 && !done; ++attempt) {
            client.poll(50);
        }

        client.stop();
        if (!done) {
            std::cerr << "selftest: timed out\n";
            return 1;
        }
        if (!answer.contains("selftest hello")) {
            std::cerr << "selftest: unexpected answer: " << answer << '\n';
            return 1;
        }
        std::cout << "selftest ok (stopReason=" << reason << ")\n";
        return 0;
    }

    int run_interactive(cli_options const& options) {
        dana::tui::terminal_session term;
        std::string                 error;
        if (!term.start(error)) {
            std::cerr << error << '\n';
            return 1;
        }
        dana::tui::terminal_session::reset_quit();

        dana::tui::acp::client client;
        auto const             argv = agent_argv(options);
        if (!client.spawn(argv, options.cwd, error) || !client.initialize(error)) {
            term.stop();
            std::cerr << "dana-tui: " << error << '\n';
            return 1;
        }

        dana::tui::app_options app_options;
        app_options.provider      = options.provider;
        app_options.model         = options.model;
        app_options.agent         = options.agent;
        app_options.theme         = options.theme;
        app_options.cwd           = options.cwd;
        app_options.yes           = options.yes;
        app_options.provider_args = options.provider_args;

        dana::tui::app ui(term, client, app_options);
        if (!ui.start(error)) {
            ui.shutdown();
            client.stop();
            term.stop();
            std::cerr << "dana-tui: " << error << '\n';
            return 1;
        }

        dana::tui::screen   frame(term.width(), term.height());
        dana::tui::renderer renderer(dana::tui::detect_color_mode());

        bool running = true;
        while (running) {
            // Poll the size every frame: a missed SIGWINCH (or one delivered
            // while we were blocked writing) must not leave the bottom of the
            // view stale.
            term.refresh_size();
            frame.resize(term.width(), term.height());
            int  cursor_x       = 0;
            int  cursor_y       = 0;
            bool cursor_visible = false;
            ui.render(frame, cursor_x, cursor_y, cursor_visible);
            if (ui.consume_redraw()) {
                renderer.invalidate();
            }
            renderer.flush(STDOUT_FILENO, frame, cursor_visible, cursor_x, cursor_y);

            std::array<pollfd, 3> descriptors{
              {
               {.fd = term.input_fd(), .events = POLLIN, .revents = 0},
               {.fd = client.fd(), .events = POLLIN, .revents = 0},
               {.fd = term.resize_fd(), .events = POLLIN, .revents = 0},
               },
            };
            int const ready = ::poll(descriptors.data(), descriptors.size(), term.poll_timeout_ms(33));
            std::vector<dana::tui::key_event> events;
            if (ready > 0) {
                if ((descriptors[0].revents & POLLIN) != 0) {
                    // Flush an already-expired lone ESC before feeding the new
                    // bytes: otherwise a late byte would be glued to the old
                    // Escape as an Alt+<key> sequence.
                    term.flush_pending_input(events);
                    if (!term.read_input(events)) {
                        running = false;
                    }
                }
                if ((descriptors[1].revents & POLLIN) != 0) {
                    client.poll(0);
                }
                if ((descriptors[2].revents & POLLIN) != 0) {
                    term.consume_resize();
                    ui.on_resize();
                }
            }
            // A lone ESC is deferred briefly so an Alt+<key> sequence split
            // across two reads (ESC then DEL for Alt+Backspace) still decodes
            // as one modified key instead of Escape followed by Backspace.
            term.flush_pending_input(events);
            for (auto const& event : events) {
                if (!ui.handle_key(event)) {
                    running = false;
                    break;
                }
            }

            if (dana::tui::terminal_session::quit_requested()) {
                running = false;
            }
            if (!client.alive() && client.fd() >= 0) {
                ui.on_agent_exit();
                running = false;
            }
            if (ui.should_quit()) {
                running = false;
            }
        }

        ui.shutdown();
        client.stop();
        term.stop();
        return 0;
    }

} // namespace

int main(int argc, char** argv) {
    (void) std::setlocale(LC_ALL, "");
    cli_options const options = parse(argc, argv);
    if (options.snapshot) {
        return run_snapshot(options);
    }
    if (options.selftest) {
        return run_selftest(options);
    }
    return run_interactive(options);
}
