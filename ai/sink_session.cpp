#include "sink_session.hpp"

#include "../runtime/errors.hpp"
#include "models.hpp"
#include "providers/registry.hpp"
#include "state.hpp"

#include <optional>
#include <string>
#include <sys/ioctl.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace dana::ai {

    namespace {

        std::string terminal_scope_or_default(cli_options const& options) {
            return options.terminal_scope.empty() ? state::terminal_scope() : options.terminal_scope;
        }

    } // namespace

    sink_setup prepare_sink(std::string_view provider_name, text::string_views args) {
        sink_setup setup;
        setup.label          = std::string(provider_name);
        auto const canonical = canonical_provider(provider_name);
        if (!canonical) {
            throw soft_error{"ai." + setup.label + ": unknown provider\n"};
        }
        setup.canonical = *canonical;
        setup.instance  = find_provider(*canonical);
        if (setup.instance == nullptr) {
            throw soft_error{"ai." + setup.label + ": unknown provider\n"};
        }

        std::vector<std::string> argv;
        argv.reserve(args.size());
        for (std::string_view const arg : args) {
            argv.emplace_back(arg);
        }

        try {
            setup.options = parse_cli_options(*setup.instance, argv);
        } catch (std::exception const& failure) {
            throw usage_error{"ai." + setup.label + ": " + failure.what() + "\n"};
        }
        if (setup.options.interactive) {
            throw usage_error{
              "ai." + setup.label + ": -i/--interactive cannot be used in a prompt chain; run it directly\n"};
        }
        // A positional token that names one of this provider's models is the
        // model, not prompt text: `prompt .note … .ai.claude opus` works like
        // `-m opus` (and the positional value wins over an explicit -m).
        for (auto it = setup.options.prompt.begin(); it != setup.options.prompt.end();) {
            if (models::is_model(setup.canonical, *it)) {
                if (auto const alias = models::resolve_alias(setup.canonical, *it)) {
                    setup.options.model =
                      alias->empty() ? std::string(models::default_model(setup.canonical)) : std::string(*alias);
                } else {
                    setup.options.model = *it;
                }
                it = setup.options.prompt.erase(it);
                continue;
            }
            ++it;
        }
        if (!setup.options.prompt.empty()) {
            throw usage_error{"ai." + setup.label +
                              ": positional prompt text is not supported in a chain; put instructions in "
                              "`.note \"...\"` before the sink or use --system\n"};
        }
        return setup;
    }

    sink_session open_sink_session(sink_setup setup) {
        sink_session session;
        session.label       = std::move(setup.label);
        session.canonical   = std::move(setup.canonical);
        session.instance    = setup.instance;
        session.options     = std::move(setup.options);
        session.scope       = terminal_scope_or_default(session.options);
        auto const& options = session.options;

        state::conversation_record resume_record;
        bool                       has_resume = false;
        if (options.new_) {
            state::clear(session.canonical, session.scope);
        } else if (options.reply) {
            auto loaded = state::load_terminal(session.canonical, session.scope);
            if (!loaded) {
                throw soft_error{"ai." + session.label + ": no chat in this terminal to reply to; start one with ai." +
                                 session.canonical + "\n"};
            }
            resume_record = *loaded;
            has_resume    = true;
        } else if (options.continue_) {
            if (auto loaded = state::load(session.canonical)) {
                resume_record = *loaded;
                has_resume    = true;
            }
        }

        session::match match;
        if (session.instance->info().needs_session) {
            session::options session_options;
            session_options.browser   = options.browser;
            session_options.profile   = options.profile;
            session_options.family    = options.family;
            session_options.open_only = options.open_only;
            session_options.exact     = options.exact;
            try {
                auto found = session::load(session.instance->info().session_target, session_options);
                if (!found) {
                    throw soft_error{"ai." + session.label + ": no signed-in session found for " +
                                     session.instance->info().session_target + "; open " +
                                     session.instance->info().origin + " in a browser once\n"};
                }
                match = *found;
            } catch (soft_error const&) {
                throw;
            } catch (std::exception const& failure) {
                throw soft_error{"ai." + session.label + ": " + failure.what() + "\n"};
            }
        }

        std::string requested = options.model;
        if (requested.empty() && has_resume) {
            requested = resume_record.model;
        }
        std::string model;
        try {
            model = session.instance->resolve_model(requested, session.instance->info().default_base_url);
        } catch (std::exception const& failure) {
            throw soft_error{"ai." + session.label + ": " + failure.what() + "\n"};
        }

        open_options open;
        open.system              = options.system;
        open.system_parts        = options.system_parts;
        open.model               = options.model;
        open.debug               = options.debug;
        open.timeout             = options.timeout;
        open.base_url            = options.base_url;
        open.api_key             = options.api_key;
        open.params              = options.params;
        open.tools               = std::move(setup.tools);
        open.tool_choice         = std::move(setup.tool_choice);
        open.context_tokens      = options.context_tokens;
        open.reserved_completion = options.reserved_completion;
        open.focus               = options.focus;
        if (has_resume) {
            open.conversation_id     = resume_record.conversation_id;
            open.history             = resume_record.history;
            open.messages            = resume_record.messages;
            open.resume              = resume_record.resume;
            open.catalog_fingerprint = resume_record.catalog;
        }

        try {
            session.chat = session.instance->open(match, model, open);
        } catch (std::exception const& failure) {
            throw soft_error{"ai." + session.label + ": " + failure.what() + "\n"};
        }
        session.match = std::move(match);
        return session;
    }

    turn_options make_turn_options(cli_options const& options, conversation const& chat) {
        turn_options turn;
        turn.json         = options.json;
        turn.raw          = options.raw;
        turn.tty          = ::isatty(STDOUT_FILENO) != 0;
        turn.no_color     = options.no_color;
        turn.debug        = options.debug;
        turn.thinking     = options.thinking;
        turn.prompt_file  = options.prompt_file;
        turn.prompt_limit = options.prompt_limit;
        turn.files        = chat.turns() == 0 ? options.files : std::vector<std::string>{};
        turn.width        = options.width;
        turn.height       = options.height;
        if (turn.tty) {
            winsize size{};
            if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0) {
                if (turn.width == 0 && size.ws_col != 0) {
                    turn.width = size.ws_col;
                }
                if (turn.height == 0 && size.ws_row != 0) {
                    turn.height = size.ws_row;
                }
            }
        }
        return turn;
    }

    std::function<std::string(std::string_view)> make_summarizer(
      provider&             instance,
      session::match const& match,
      std::string_view      model,
      std::size_t           context_tokens,
      std::size_t           reserved_completion) {
        std::string const model_name   = std::string(model);
        provider* const   provider_ptr = &instance;
        return
          [provider_ptr, match, model_name, context_tokens, reserved_completion](std::string_view text) -> std::string {
              if (text.empty()) {
                  return {};
              }
              try {
                  open_options open;
                  open.system =
                    "You compact an AI coding agent's conversation. Summarize the "
                    "provided transcript into a short, dense note. Preserve the user's "
                    "goal, decisions made, files and paths touched, commands run and "
                    "their outcomes, unresolved errors, and the next step. Omit "
                    "pleasantries and repeated tool output. Output only the summary.";
                  open.context_tokens      = context_tokens;
                  open.reserved_completion = reserved_completion;
                  auto         conv        = provider_ptr->open(match, model_name, open);
                  turn_options turn;
                  turn.no_color      = true;
                  auto const  out    = [](std::string_view) {};
                  auto const  err    = [](std::string_view) {};
                  std::string prompt = "Summarize this transcript:\n\n";
                  prompt.append(text);
                  auto const result = run_turn(*conv, *provider_ptr, prompt, turn, out, err);
                  if (result.status != 0) {
                      return {};
                  }
                  return result.answer;
              } catch (...) {
                  return {};
              }
          };
    }

    std::function<std::string(std::string_view)> make_summarizer(sink_session const& session) {
        if (session.instance == nullptr || !session.chat || !session.chat->native_tools()) {
            return {};
        }
        return make_summarizer(
          *session.instance,
          session.match,
          session.chat->model(),
          session.options.context_tokens,
          session.options.reserved_completion);
    }

    void save_sink_state(sink_session const& session) {
        try {
            state::conversation_record record;
            record.conversation_id = session.chat->conversation_id();
            record.model           = session.chat->model();
            record.history         = session.chat->history();
            record.messages        = session.chat->messages();
            record.resume          = session.chat->resume();
            record.catalog         = session.chat->catalog_fingerprint();
            std::ignore            = state::save(session.canonical, record, session.scope);
        } catch (std::exception const&) {
            // A state write can never fail the turn.
            (void) 0;
        }
    }

} // namespace dana::ai
