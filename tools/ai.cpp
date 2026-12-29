#include "../agents/agent_flags.hpp"
#include "../agents/naming.hpp"
#include "../agents/nodes.hpp"
#include "../ai/cli.hpp"
#include "../ai/debate.hpp"
#include "../ai/models.hpp"
#include "../ai/providers/registry.hpp"
#include "../ai/sink_session.hpp"
#include "../ai/state.hpp"
#include "../core/env.hpp"
#include "../core/fs.hpp"
#include "../core/process.hpp"
#include "../core/state.hpp"
#include "../core/strings.hpp"
#include "../mcp/mcp_client.hpp"
#include "../runtime/alias.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/catalog_snapshot.hpp"
#include "../runtime/completion.hpp"
#include "../runtime/diagnostics.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/permission.hpp"
#include "../runtime/question.hpp"
#include "../runtime/signals.hpp"
#include "../runtime/sink.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/terminal.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_descriptor.hpp"
#include "../runtime/tool_exec.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <ostream>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <sys/ioctl.h>
#include <system_error>
#include <unistd.h>
#include <unordered_set>
#include <vector>

namespace {

    using namespace dana;

    struct ai_provider {
        std::string_view name;
        std::string_view label;
        /// Speaks the OpenAI-compatible HTTP API instead of replaying a web session.
        bool api   = false;
        /// A local server the tool discovers on its own (LM Studio).
        bool local = false;
        // GCC's -Wmissing-field-initializers wants a member initializer so the
        // designators above stay warning-free; clang-tidy calls the empty ones
        // redundant. Keep both quiet, as `stage.hpp` does.
        // NOLINTBEGIN(readability-redundant-member-init)
        std::string_view base_url{}; // default API root, empty = discovered
        std::string_view base_url_env{};
        std::string_view key_env{};
        std::string_view model_env{};
        std::string_view default_model{}; // used when no -m/env model is set
        // NOLINTEND(readability-redundant-member-init)
        /// The prompt family: `chat` for a browser session, `ai` for an API.
        std::string_view family = "ai";
        /// The prompt suffix when it differs from the canonical provider name
        /// (`ai.gap` is the `gap-api` provider).
        std::string_view prompt_name;
    };

    std::string_view display_name(ai_provider const& provider) {
        return provider.prompt_name.empty() ? provider.name : provider.prompt_name;
    }

    std::string prompt_name(ai_provider const& provider) {
        return std::string(provider.family) + "." + std::string(display_name(provider));
    }

    // --print-prompt, --print-session and --list answer on stdout without an
    // assistant turn, so there is no plain answer to read back.
    bool inspect_only(text::string_views args) {
        return std::ranges::any_of(args, [](std::string_view arg) {
            return arg == "--print-prompt" || arg == "--print-session" || arg == "--list" || arg == "--models";
        });
    }

    // A change prompt (`.verify`, `.git-dirty`) that found nothing publishes
    // `no_changes`. An AI sink must not spend a turn on the context a selector
    // step leaves behind (`.symbol X .verify .ai.*`, `.files X .verify .chat.*`).
    void refuse_if_no_changes() {
        if (auto const flag = context.prior().get(fact_keys::no_changes); flag && !flag->empty()) {
            throw soft_error{std::string(context.name()) + ": no changes to verify; nothing to send\n"};
        }
    }

    std::string render_help_ai_debate() {
        std::string out;
        out += "Usage: prompt <other prompts...> .ai.debate PROVIDER PROVIDER [PROVIDER...] [DEBATE-OPTIONS]\n";
        out += "       prompt .ai.debate PROVIDER PROVIDER [PROVIDER...] [DEBATE-OPTIONS]\n";
        out += '\n';
        out += "Ask two or more AIs the same question, then let each verify the previous answer:\n";
        out += "the first answer is passed to the next AI as \"Another AI said: …\" with a\n";
        out += "verification request, and every later turn carries the newest answer around the\n";
        out += "ring. Each AI keeps its own conversation, so later turns only carry the other\n";
        out += "AI's latest answer.\n";
        out += '\n';
        out += "The prompt is a sink: it waits until every prompt before it has run, sends their\n";
        out += "combined text to the panel as the question, and (by default) replaces the\n";
        out += "running context with the last answer. Sinks may appear anywhere in a chain.\n";
        out += '\n';
        out += "Providers: chatgpt, claude, grok, deepseek (dseek), gap, kimi, perplexity (pplx),\n";
        out += "avalai, gemini (browser sessions) — plus their API variants chatgpt-api,\n";
        out += "claude-api, dseek-api, gap-api, gemini-api, grok-api, kimi-api, perplexity-api\n";
        out += "and avalai-api, and the other API providers lms (lmstudio, a local LM Studio\n";
        out += "server), openai (oai, OPENAI_API_KEY) and openrouter (OPENROUTER_API_KEY) — in\n";
        out += "the order they should speak.\n";
        out += '\n';
        out += render_sink_help();
        out += '\n';
        out += "Debate options (passed to ai.debate):\n";
        out += "  --rounds N                  Full passes through the providers (default: 2)\n";
        out += "  --until-agree               Stop after a pass in which every AI votes AGREE\n";
        out += "  --instruction TEXT          Verification request appended to every turn\n";
        out += "  --no-instruction            Relay the answer with no verification request\n";
        out += "  --context last|all          Last answer (default) or the labelled transcript\n";
        out += "  --transcript                Same as --context all\n";
        out += "  -c, --continue              Continue each provider's last debate chat\n";
        out += "  --new                       Start fresh chats and forget the saved debate\n";
        out += "  -m, --model PROVIDER=MODEL  Pick one provider's model (repeatable)\n";
        out += "  -s, --system TEXT           System / custom instructions for every provider\n";
        out += "  -f, --file PATH             Attach a local file to each first turn (repeatable)\n";
        out += "  --prompt-file               Force uploading the prompt as a text file\n";
        out += "  --no-prompt-file            Never upload the prompt as a text file\n";
        out += "  --prompt-limit BYTES        Override each provider's prompt-file threshold\n";
        out += "  --base-url URL              API root for the API providers\n";
        out += "  --api-key KEY               API key for the API providers\n";
        out += "  --param KEY=VALUE           Extra request parameter for them (repeatable)\n";
        out += "  --show-thinking             Show the models' reasoning on stderr\n";
        out += "  --no-thinking               Hide the models' reasoning\n";
        out += "  --json                      Emit one JSON event per line (provider/round tags)\n";
        out += "  --raw                       Print only the answers\n";
        out += "  --tty                       Render as if stdout/stderr were terminals\n";
        out += "  --copy                      Copy the chosen context to the clipboard\n";
        out += "  --timeout SECONDS           Per-request timeout (default: 600)\n";
        out += "  --print-prompt              Print the first turn and template, then exit\n";
        out += "  --print-session             Show each provider's session and exit\n";
        out += "  --list                      List the available providers and exit\n";
        out += "  -h, --help                  Show this help message\n";
        out += '\n';
        out += "Notes:\n";
        out += "  - Use a preceding .note (or --system) for instructions; positional prompt text\n";
        out += "    is rejected because stdin carries the question.\n";
        out += "  - Every web provider needs a signed-in browser session; the API providers\n";
        out += "    need their endpoint / API key instead. Sessions are loaded up front, before\n";
        out += "    the first turn.\n";
        out += "  - The final answer (or --context all) becomes the chain context and clipboard.\n";
        out += "    Chain .save after the sink to keep it, or .chat.kimi to summarise the debate.\n";
        out += "  - Every debate saves the panel's chats under $XDG_STATE_HOME/ai/; -c resumes\n";
        out += "    the last debate between the same providers and --new discards it.\n";
        return out;
    }

    // The model candidates for one provider, offered after `-m`/`--model` (and for
    // the `--model=` form). Returns true when the token is a model position, so a
    // caller can fall back to its other candidates otherwise.
    bool complete_ai_model(dana::completion_request const& request, std::ostream& out, std::string_view provider) {
        constexpr std::string_view kModelFlag  = "--model=";
        bool const                 equals_form = request.prefix.starts_with(kModelFlag);
        bool const                 value_position =
          !request.prior_args.empty() && (request.prior_args.back() == "-m" || request.prior_args.back() == "--model");
        // A bare positional word is the model too (`prompt .note … .chat.claude opus`),
        // but only when it is not the value of some other flag.
        bool const after_flag = !request.prior_args.empty() && request.prior_args.back().starts_with('-');
        bool const positional = !equals_form && !value_position && !after_flag && !request.prefix.starts_with('-');
        if (!equals_form && !value_position && !positional) {
            return false;
        }

        auto models = ai::models::completion_list(provider);
        // The browser-backed provider can use model ids from its matching API
        // variant as well. Keep the static catalogs as the source of truth and
        // offer the API catalog as additional candidates (e.g. gap-api's
        // gpt-6-luna), without doing network I/O during shell completion.
        std::string api_provider(provider);
        if (!provider.ends_with("-api") && (provider == "avalai" || provider == "chatgpt" || provider == "claude" ||
                                            provider == "dseek" || provider == "gap" || provider == "gemini" ||
                                            provider == "grok" || provider == "kimi" || provider == "perplexity"))
        {
            api_provider += "-api";
            for (auto const& model : ai::models::completion_list(api_provider)) {
                if (std::ranges::find(models, model) == models.end()) {
                    models.push_back(model);
                }
            }
        }
        if (positional && models.empty()) {
            return false;
        }
        std::string_view const default_model = ai::models::default_model(provider);
        auto const             description   = [&](std::string_view model) -> std::string_view {
            return std::string_view{model} == default_model ? "default model" : std::string_view{};
        };

        if (equals_form) {
            std::string_view const typed = request.prefix.substr(kModelFlag.size());
            for (auto const& model : models) {
                if (!dana::completion::matches(typed, model)) {
                    continue;
                }
                std::string value{kModelFlag};
                value += model;
                dana::completion::write_item(out, value, description(model));
            }
            return true;
        }
        for (auto const& model : models) {
            if (dana::completion::matches(request.prefix, model)) {
                dana::completion::write_item(out, model, description(model));
            }
        }
        return true;
    }

    void complete_ai_chatgpt(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "chatgpt");
    }

    void complete_ai_claude(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "claude");
    }

    void complete_ai_dseek(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "dseek");
    }

    void complete_ai_gap(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "gap");
    }

    void complete_ai_gemini(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "gemini");
    }

    void complete_ai_grok(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "grok");
    }

    void complete_ai_kimi(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "kimi");
    }

    void complete_ai_perplexity(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "perplexity");
    }

    void complete_ai_avalai(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "avalai");
    }

    void complete_ai_chatgpt_api(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "chatgpt-api");
    }

    void complete_ai_claude_api(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "claude-api");
    }

    void complete_ai_dseek_api(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "dseek-api");
    }

    void complete_ai_gap_api(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "gap-api");
    }

    void complete_ai_gemini_api(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "gemini-api");
    }

    void complete_ai_grok_api(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "grok-api");
    }

    void complete_ai_kimi_api(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "kimi-api");
    }

    void complete_ai_perplexity_api(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "perplexity-api");
    }

    void complete_ai_avalai_api(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "avalai-api");
    }

    void complete_ai_lms(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "lms");
    }

    void complete_ai_openai(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "openai");
    }

    void complete_ai_openrouter(dana::completion_request const& request, std::ostream& out) {
        complete_ai_model(request, out, "openrouter");
    }

    void complete_ai_debate(dana::completion_request const& request, std::ostream& out) {
        using dana::completion::item;
        static constexpr std::array<item, 25> kProviders = {
          {
           {.value = "chatgpt", .description = "ChatGPT (web)"},
           {.value = "claude", .description = "Claude (web)"},
           {.value = "grok", .description = "Grok (web)"},
           {.value = "deepseek", .description = "DeepSeek"},
           {.value = "dseek", .description = "DeepSeek (alias)"},
           {.value = "gap", .description = "GapGPT"},
           {.value = "gemini", .description = "Gemini"},
           {.value = "kimi", .description = "Kimi"},
           {.value = "perplexity", .description = "Perplexity (web)"},
           {.value = "pplx", .description = "Perplexity (web, alias)"},
           {.value = "avalai", .description = "AvalAI Chat"},
           {.value = "chatgpt-api", .description = "ChatGPT API"},
           {.value = "claude-api", .description = "Claude API"},
           {.value = "dseek-api", .description = "DeepSeek API"},
           {.value = "gap-api", .description = "GapGPT API"},
           {.value = "gemini-api", .description = "Gemini API"},
           {.value = "grok-api", .description = "Grok API"},
           {.value = "kimi-api", .description = "Kimi API"},
           {.value = "perplexity-api", .description = "Perplexity API"},
           {.value = "avalai-api", .description = "AvalAI API"},
           {.value = "lms", .description = "LM Studio (local)"},
           {.value = "lmstudio", .description = "LM Studio (alias)"},
           {.value = "openai", .description = "OpenAI API"},
           {.value = "oai", .description = "OpenAI API (alias)"},
           {.value = "openrouter", .description = "OpenRouter"},
           },
        };
        // -m/--model takes PROVIDER=MODEL, so complete the provider half there,
        // and the model half once a provider is named.
        if (
          !request.prior_args.empty() && (request.prior_args.back() == "-m" || request.prior_args.back() == "--model"))
        {
            auto const equals = request.prefix.find('=');
            if (equals != std::string_view::npos) {
                std::string_view const provider = request.prefix.substr(0, equals);
                std::string_view const typed    = request.prefix.substr(equals + 1);
                if (auto const* entry = ai::models::find(provider)) {
                    for (auto const& model : ai::models::list(provider)) {
                        if (!dana::completion::matches(typed, model)) {
                            continue;
                        }
                        std::string value{provider};
                        value += '=';
                        value += model;
                        dana::completion::write_item(
                          out,
                          value,
                          std::string_view{model} == entry->default_model ? "default model" : "");
                    }
                    return;
                }
            }
            for (auto const& provider : kProviders) {
                std::string value{provider.value};
                value += '=';
                if (dana::completion::matches(request.prefix, value)) {
                    dana::completion::write_item(out, value, provider.description);
                }
            }
            return;
        }
        dana::completion::write_items(out, request.prefix, kProviders);
    }

    constexpr std::array<std::string_view, 21> kReplyProviders{
      "chatgpt",    "claude",   "dseek",          "gap",        "gemini",    "grok",    "kimi",
      "perplexity", "avalai",   "chatgpt-api",    "claude-api", "dseek-api", "gap-api", "gemini-api",
      "grok-api",   "kimi-api", "perplexity-api", "avalai-api", "lms",       "openai",  "openrouter",
    };

    std::optional<std::string> canonical_provider(std::string_view name) {
        return ai::canonical_provider(name);
    }

    // A direct `.reply`/`.ai.reply` in a terminal or TUI session carries the last
    // actor in the chain scope; use it to infer the provider when no chain fact does.
    std::optional<std::string> provider_from_reply_actor() {
        chain_scope const* const scope = context.scope();
        if (scope == nullptr || scope->reply_actor.empty()) {
            return std::nullopt;
        }
        std::string_view const actor_view(scope->reply_actor);
        if (actor_view.starts_with("ai.") || actor_view.starts_with("chat.")) {
            auto const parsed = agents::parse_agent_prompt(actor_view);
            if (!parsed.provider.empty()) {
                std::string const qualified =
                  std::string(agents::to_string(parsed.mode)) + "." + std::string(parsed.provider);
                if (auto const canonical = canonical_provider(qualified)) {
                    return canonical;
                }
            }
        }
        return canonical_provider(actor_view);
    }

    std::optional<std::string> reply_answer_from_scope() {
        chain_scope const* const scope = context.scope();
        if (scope == nullptr || scope->reply_answer.empty()) {
            return std::nullopt;
        }
        return scope->reply_answer;
    }

    // The API providers run in-process: no child process, no context-file side
    // channel. The styled/JSON stream still goes to the terminal through
    // write_stdout/write_stderr, and the plain answer replaces out() afterwards, so
    // the chain and clipboard never see frames.
    void execute_ai_native(std::string_view provider, text::string_views args, std::string_view chain_text) {
        auto setup = ai::prepare_sink(provider, args);
        if (setup.options.print_prompt) {
            context.out() = std::string(chain_text);
            return;
        }
        if (setup.options.list) {
            context.out() = ai::list_models_text(*setup.instance, setup.options);
            return;
        }
        if (setup.options.print_session) {
            context.out() = ai::session_report_text(*setup.instance, setup.options);
            return;
        }

        auto                     session = ai::open_sink_session(std::move(setup));
        chain_scope const* const scope   = context.scope();
        if (scope != nullptr) {
            scope->emit_progress(
              model_event{.provider = session.canonical, .model = std::string(session.chat->model())});
        }
        ai::turn_options turn = ai::make_turn_options(session.options, *session.chat);
        turn.on_event         = [scope](ai::stream_event const& event) {
            if (scope == nullptr) {
                return;
            }
            if (event.kind == ai::event_kind::thinking) {
                scope->emit_progress(thinking_event{event.text});
            } else if (event.kind == ai::event_kind::usage) {
                scope->emit_progress(usage_event{event.data});
            }
        };

        auto const out = [](std::string_view chunk) {
            context.write_stdout(chunk);
        };
        auto const err = [](std::string_view chunk) {
            context.write_stderr(chunk);
        };
        auto const outcome = ai::run_turn(*session.chat, *session.instance, chain_text, turn, out, err);
        context.out()      = outcome.answer;

        if (outcome.status == 0) {
            ai::save_sink_state(session);
            context.published().set(fact_keys::ai_provider, provider);
            if (!context.out().empty()) {
                context.published().set(fact_keys::ai_answer, context.out());
            }
            return;
        }
        throw tool_error{1,
                         "ai." + std::string(provider) + ": the turn failed\n",
                         context.out(),
                         context.no_clipboard(),
                         context.input().piped()};
    }

    // Resolve a provider token in the mode the prompt name selected: `ai.gap`
    // means the API variant (`gap-api`) when one exists, while `chat.gap`
    // always means the browser-session provider.
    std::string canonical_for_mode(agents::agent_mode mode, std::string_view name) {
        if (name.starts_with("ai.") || name.starts_with("chat.")) {
            if (auto const canonical = canonical_provider(name); canonical) {
                return *canonical;
            }
        }
        std::string const qualified = std::string(agents::to_string(mode)) + "." + std::string(name);
        if (auto const canonical = canonical_provider(qualified); canonical) {
            return *canonical;
        }
        return std::string(name);
    }

    void execute_ai_argv(std::string_view provider, text::string_views args, std::string_view chain_text) {
        // A `.paths.hide` earlier in the chain published the mapping: hide what the
        // model reads, reveal what the user gets back. `--print-prompt` must show
        // exactly what would be sent, so it keeps the hidden form.
        alias::table aliases;
        if (auto const fact = context.prior().get(fact_keys::path_alias)) {
            if (auto decoded = alias::decode(*fact)) {
                aliases = std::move(*decoded);
            }
        }
        bool const        inspect        = inspect_only(args);
        std::string const hidden_context = inspect ? std::string(chain_text) : aliases.hide(chain_text);

        if (!inspect) {
            refuse_if_no_changes();
            if (text::strip_newlines(hidden_context).empty()) {
                throw soft_error{std::string(context.name()) + ": no chain context to send\n"};
            }
        }

        auto const canonical = canonical_provider(provider);
        if (!canonical) {
            throw soft_error{"ai." + std::string(provider) + ": unknown provider\n"};
        }
        execute_ai_native(*canonical, args, hidden_context);
        if (!inspect && !aliases.empty()) {
            context.out() = aliases.reveal(context.out());
            if (!context.out().empty()) {
                context.published().set(fact_keys::ai_answer, context.out());
            }
        }
    }

    // `.ai.reply`: continue the chat this terminal talked to last (or the one the
    // previous AI sink in this chain started), sending only the newly appended
    // text. Provider options are forwarded unchanged; `-c` and `--reply` are ours.
    node_task execute_ai_reply() {
        std::string const             prefix = "ai.reply: ";
        std::string                   provider;
        bool                          global = false;
        std::vector<std::string_view> forward;

        for (std::size_t i = 0; i < context.args().size(); ++i) {
            std::string_view const arg = context.args()[i];
            if (arg == "--provider") {
                if (i + 1 >= context.args().size()) {
                    throw usage_error{prefix + "--provider needs a name\n"};
                }
                provider = std::string(context.args()[++i]);
                continue;
            }
            if (arg.starts_with("--provider=")) {
                provider = std::string(arg.substr(std::string_view{"--provider="}.size()));
                continue;
            }
            if (arg == "--any" || arg == "--global") {
                global = true;
                continue;
            }
            if (arg == "--here") {
                continue; // default
            }
            forward.push_back(arg);
        }

        // A leading bare provider (`prompt .ai.reply gap`) is friendlier than the
        // explicit flag; anything else stays a provider option.
        if (provider.empty() && !forward.empty()) {
            if (auto const canonical = canonical_provider(forward.front())) {
                provider = *canonical;
                forward.erase(forward.begin());
            }
        }

        facts prior = context.prior();
        // The chain scope carries the previous answer when a direct reply token
        // runs in a fresh child process; use it to drop the duplicated prefix.
        std::string scope_answer;
        if (!prior.get(fact_keys::ai_answer)) {
            if (auto const answer = reply_answer_from_scope()) {
                scope_answer = *answer;
                prior.set(fact_keys::ai_answer, scope_answer);
            }
        }
        if (provider.empty()) {
            if (auto const previous = prior.get(fact_keys::ai_provider)) {
                if (*previous == "debate") {
                    throw usage_error{prefix + "the last AI here was a debate; name a provider, e.g. .ai.reply grok\n"};
                }
                if (auto const canonical = canonical_provider(*previous)) {
                    provider = *canonical;
                }
            }
        }
        if (provider.empty() && prior.get(fact_keys::ai_answer)) {
            if (auto const from_actor = provider_from_reply_actor()) {
                provider = *from_actor;
            }
        }
        if (provider.empty()) {
            if (auto const last = agents::last_ai_provider(global)) {
                if (*last == "debate") {
                    throw usage_error{
                      prefix + "the last AI chat here was a debate; name a provider, e.g. .ai.reply grok\n"};
                }
                if (auto const canonical = canonical_provider(*last)) {
                    provider = *canonical;
                } else {
                    throw soft_error{prefix + "unknown provider in the saved terminal state: " + *last + "\n"};
                }
            }
        }
        if (provider.empty()) {
            throw soft_error{prefix + "no AI chat found" + (global ? " yet" : " in this terminal yet") +
                             "; start one with .ai.<provider>, or name a provider\n"};
        }

        // The chat already holds the previous answer, so sending it again would
        // duplicate it. Drop it when it is exactly the context prefix (the usual
        // `<answer> + blank line + new instruction` shape) and send only the rest.
        std::string_view chain_text = context.text();
        if (auto const previous = prior.get(fact_keys::ai_answer)) {
            std::string_view answer = *previous;
            while (!answer.empty() && (answer.back() == '\n' || answer.back() == '\r')) {
                answer.remove_suffix(1);
            }
            auto const is_space = [](char c) {
                return c == '\n' || c == '\r' || c == ' ' || c == '\t';
            };
            if (!answer.empty() && chain_text.starts_with(answer)) {
                std::string_view rest = chain_text.substr(answer.size());
                if (rest.empty() || is_space(rest.front())) {
                    while (!rest.empty() && is_space(rest.front())) {
                        rest.remove_prefix(1);
                    }
                    chain_text = rest;
                }
            }
        }
        if (chain_text.empty()) {
            throw usage_error{prefix + "nothing new to send; put the reply in a .note before .ai.reply\n"};
        }

        std::vector<std::string_view> args;
        args.reserve(forward.size() + 2);
        args.emplace_back("-c");
        // `--any` continues the globally newest chat, which a terminal mirror may
        // not hold; the default continues this terminal's own chat.
        if (!global) {
            args.emplace_back("--reply");
        }
        args.insert(args.end(), forward.begin(), forward.end());
        execute_ai_argv(provider, args, chain_text);

        co_return;
    }

    // The API providers speak an OpenAI-compatible HTTP API, so they have no
    // browser session, no upload endpoint and no prompt-file fallback: the flags
    // are the endpoint, the key and the raw inference parameters.
    std::string render_api_provider_options(ai_provider const& provider) {
        std::string out;
        out += "Provider options (passed to ";
        out += prompt_name(provider);
        out += "):\n";
        out += "  -f, --file PATH             Attach a local file to the first message: text is\n";
        out += "                              inlined, images become data URLs (repeatable)\n";
        out += "  -m, --model NAME            Model id (default: $";
        out += provider.model_env;
        if (!provider.default_model.empty()) {
            out += ", else ";
            out += provider.default_model;
        }
        if (provider.local) {
            out += ", else the first chat model the server lists";
        }
        out += ")\n";
        out += "  -s, --system TEXT           System / custom instructions\n";
        out += "  -c, --continue              Continue the last conversation with this provider\n";
        out += "  --new                       Start a fresh conversation\n";
        out += "  --base-url URL              API root (default: $";
        out += provider.base_url_env;
        if (provider.local) {
            out += ", then the cached\n";
            out += "                              endpoint, then the usual local ports)\n";
        } else {
            out += ", then\n";
            out += "                              ";
            out += provider.base_url;
            out += ")\n";
        }
        out += "  --api-key KEY               API key (default: $";
        out += provider.key_env;
        out += ")\n";
        out += "  --param KEY=VALUE           Extra request parameter, e.g. temperature=0.2 (repeatable)\n";
        out += "  --show-thinking             Show the model's reasoning on stderr\n";
        out += "  --no-thinking               Hide the model's reasoning\n";
        out += "  --json                      Emit one JSON event per line\n";
        out += "  --raw                       Print only the answer text\n";
        out += "  --tty                       Render as if stdout/stderr were terminals (pipe-friendly)\n";
        out += "  --copy                      Copy the answer to the clipboard\n";
        out += "  --timeout SECONDS           Request timeout (default: 600)\n";
        out += "  --print-prompt              Print the prompt that would be sent and exit\n";
        out += "  --print-session             Show the endpoint, model and reachability, then exit\n";
        out += "  --list                      List the available providers and models, then exit\n";
        out += "  -h, --help                  Show this help message\n";
        out += '\n';
        out += "Notes:\n";
        out += "  - Use a preceding .note (or --system) for instructions; positional prompt text\n";
        out += "    is rejected because stdin carries the chain context.\n";
        out += "  - The model's reasoning stays on stderr and is never part of the chain context.\n";
        out += "  - There is no browser session and no upload endpoint: -f files are inlined\n";
        out += "    into the message, --prompt-file is refused, and an oversized prompt is sent\n";
        out += "    inline (raise the model's context length instead).\n";
        if (provider.local) {
            out += "  - LM Studio must be running its local server (`lms server start`, or\n";
            out += "    Developer → Local Server). The endpoint comes from --base-url, $";
            out += provider.base_url_env;
            out += ", the\n";
            out += "    cached one, then the usual local ports, then `lms status`.\n";
        } else {
            out += "  - Any OpenAI-compatible endpoint works (OpenRouter, Groq, vLLM): set $";
            out += provider.base_url_env;
            out += '\n';
            out += "    to its API root and $OPENAI_MODEL to its model id.\n";
        }
        out += "  - --show-context prints the source prompts in the final output; --print-prompt\n";
        out += "    prints exactly what this sink receives.\n";
        return out;
    }

    std::string render_help_ai_reply() {
        std::string out;
        out +=
          "Usage: prompt <other prompts...> .ai.reply [PROVIDER] [--provider NAME] [--any] [SINK-OPTIONS] "
          "[PROVIDER-OPTIONS]\n";
        out += "       prompt .ai.reply [PROVIDER] [--provider NAME] [--any] [SINK-OPTIONS] [PROVIDER-OPTIONS]\n";
        out += '\n';
        out += "Reply in the AI chat this terminal talked to last and use its answer as the new\n";
        out += "chain context, e.g. after `.chat.gap`:\n";
        out += "  prompt .note \"implement it; switch to build mode\" .ai.reply\n";
        out += '\n';
        out += "The provider is inferred: an explicit PROVIDER/--provider, else the AI sink\n";
        out += "earlier in the same chain, else the chat this terminal sent last (read from the\n";
        out += "per-terminal state bin/ai keeps). `--any` reads the globally newest chat. Every\n";
        out += "provider option is forwarded as the sink would receive it; the `-c` and\n";
        out += "`--reply` state flags are supplied for you.\n";
        out += '\n';
        out += render_sink_help();
        out += '\n';
        out += "Reply options:\n";
        out += "  PROVIDER, --provider NAME  Use this provider: chatgpt, claude, dseek, gap, gemini, grok,\n";
        out += "                             kimi, perplexity, avalai, chatgpt-api, claude-api,\n";
        out += "                             dseek-api, gap-api, gemini-api, grok-api, kimi-api,\n";
        out += "                             perplexity-api, avalai-api, lms, openai, openrouter\n";
        out += "  --any, --global            Use the globally newest chat instead of this terminal's\n";
        out += "  --here                     Require this terminal (the default)\n";
        out += "  -h, --help                 Show this help message\n";
        out += '\n';
        out += "Notes:\n";
        out += "  - Chained right after an AI sink, the previous answer is dropped from the\n";
        out += "    message: only the text appended after it (usually a `.note`) is sent.\n";
        out += "  - All provider options are accepted (`-m`, `-s`, `-f`, `--new`, `--show-thinking`,\n";
        out += "    `--print-session`, …); see the sink's `--help`.\n";
        out += "  - This continues the single-provider chats. When the last chat here was a\n";
        out += "    debate, name a provider (`.ai.reply grok`) to continue its side.\n";
        out += '\n';
        out += "Examples:\n";
        out += "  prompt .note \"implement it\" .ai.reply\n";
        out += "  prompt ... .plan .chat.gap .note \"impl it; switch to build mode\" .ai.reply\n";
        out += "  prompt .note \"continue on a smaller model\" .ai.reply --provider dseek -m deepseek-chat\n";
        out += "  prompt .last.ai .note \"compare with the above\" .ai.reply\n";
        return out;
    }

    // The provider `.ai.reply` will continue, as far as the typed arguments say (an
    // explicit `--provider NAME` or a leading PROVIDER). Used only to pick the model
    // list after `-m`; the runtime resolution also consults the chain facts and the
    // terminal marker.
    std::optional<std::string> reply_provider_from_args(text::string_views args) {
        for (std::size_t i = 0; i < args.size(); ++i) {
            if (args[i] == "--provider" && i + 1 < args.size()) {
                return canonical_provider(args[i + 1]);
            }
            if (args[i].starts_with("--provider=")) {
                return canonical_provider(args[i].substr(11));
            }
        }
        for (auto const& arg : args) {
            if (arg.empty() || arg.front() == '-') {
                continue;
            }
            if (auto const provider = canonical_provider(arg)) {
                return provider;
            }
        }
        return std::nullopt;
    }

    void complete_ai_reply(dana::completion_request const& request, std::ostream& out) {
        using dana::completion::item;
        static constexpr std::array<item, 25> kProviders = {
          {
           {.value = "chatgpt", .description = "ChatGPT"},
           {.value = "claude", .description = "Claude"},
           {.value = "dseek", .description = "DeepSeek"},
           {.value = "deepseek", .description = "DeepSeek (alias)"},
           {.value = "gap", .description = "GapGPT"},
           {.value = "gemini", .description = "Gemini"},
           {.value = "grok", .description = "Grok"},
           {.value = "kimi", .description = "Kimi"},
           {.value = "perplexity", .description = "Perplexity (web)"},
           {.value = "pplx", .description = "Perplexity (web, alias)"},
           {.value = "avalai", .description = "AvalAI Chat"},
           {.value = "chatgpt-api", .description = "ChatGPT API"},
           {.value = "claude-api", .description = "Claude API"},
           {.value = "dseek-api", .description = "DeepSeek API"},
           {.value = "gap-api", .description = "GapGPT API"},
           {.value = "gemini-api", .description = "Gemini API"},
           {.value = "grok-api", .description = "Grok API"},
           {.value = "kimi-api", .description = "Kimi API"},
           {.value = "perplexity-api", .description = "Perplexity API"},
           {.value = "avalai-api", .description = "AvalAI API"},
           {.value = "lms", .description = "LM Studio (local)"},
           {.value = "lmstudio", .description = "LM Studio (alias)"},
           {.value = "openai", .description = "OpenAI API"},
           {.value = "oai", .description = "OpenAI API (alias)"},
           {.value = "openrouter", .description = "OpenRouter"},
           },
        };
        if (dana::completion::write_values_after_flag(out, request, "--provider", kReplyProviders)) {
            return;
        }
        if (auto const provider = reply_provider_from_args(request.prior_args)) {
            if (complete_ai_model(request, out, *provider)) {
                return;
            }
        } else if (
          !request.prior_args.empty() && (request.prior_args.back() == "-m" || request.prior_args.back() == "--model"))
        {
            // No provider named yet, so there is no model list to offer.
            return;
        }
        dana::completion::write_items(out, request.prefix, kProviders);
    }

    std::string render_help_ai(ai_provider const& provider) {
        std::string const name = prompt_name(provider);
        std::string       out;
        out += "Usage: prompt <other prompts...> .";
        out += name;
        out += " [SINK-OPTIONS] [PROVIDER-OPTIONS]\n";
        out += "       prompt .";
        out += name;
        out += " [SINK-OPTIONS] [PROVIDER-OPTIONS]\n";
        out += '\n';
        out += "Send the accumulated chain context to ";
        out += provider.label;
        out += " and use the answer as the new chain context.\n";
        out += '\n';
        out += "The prompt is a sink: it waits until every prompt before it has run, sends their\n";
        out += "combined text to ";
        out += provider.label;
        out += ", and (by default) replaces the running\n";
        out += "context with its answer. Sinks may appear anywhere in a chain.\n";
        out += '\n';
        out += render_sink_help();
        out += '\n';
        if (provider.api) {
            out += render_api_provider_options(provider);
            return out;
        }
        out += "Provider options (passed to ";
        out += name;
        out += "):\n";
        out += "  -f, --file PATH             Upload and attach a local file (repeatable)\n";
        out += "  --prompt-file               Force uploading the prompt as a text file\n";
        out += "  --no-prompt-file            Never upload the prompt as a text file\n";
        out += "  --prompt-limit BYTES        Override the automatic prompt-file threshold\n";
        out += "  -m, --model NAME            Provider model\n";
        out += "  -s, --system TEXT           System / custom instructions\n";
        out += "  -c, --continue              Continue the last conversation with this provider\n";
        out += "  --new                       Start a fresh conversation\n";
        out += "  --show-thinking             Show the model's reasoning on stderr\n";
        out += "  --no-thinking               Hide the model's reasoning\n";
        out += "  --json                      Emit one JSON event per line\n";
        out += "  --raw                       Print only the answer text\n";
        out += "  --tty                       Render as if stdout/stderr were terminals (pipe-friendly)\n";
        out += "  --copy                      Copy the answer to the clipboard\n";
        out += "  --timeout SECONDS           Request timeout (default: 600)\n";
        out += "  --print-prompt              Print the prompt that would be sent and exit\n";
        out += "  --list                      List available providers and exit\n";
        out += "  --print-session             Show the browser session that would be used\n";
        out += "  -h, --help                  Show this help message\n";
        out += '\n';
        out += "Notes:\n";
        out += "  - Use a preceding .note (or --system) for instructions; positional prompt text\n";
        out += "    is rejected because stdin carries the chain context.\n";
        out += "  - The model's reasoning stays on stderr and is never part of the chain context.\n";
        out += "  - --show-context prints the source prompts in the final output; --print-prompt\n";
        out += "    prints exactly what this sink receives.\n";
        return out;
    }

    constexpr ai_provider kChatgpt{.name = "chatgpt", .label = "ChatGPT", .family = "chat"};
    constexpr ai_provider kClaude{.name = "claude", .label = "Claude", .family = "chat"};
    constexpr ai_provider kDseek{.name = "dseek", .label = "DeepSeek", .family = "chat"};
    constexpr ai_provider kGap{.name = "gap", .label = "GapGPT", .family = "chat"};
    constexpr ai_provider kGemini{.name = "gemini", .label = "Gemini", .family = "chat"};
    constexpr ai_provider kGrok{.name = "grok", .label = "Grok", .family = "chat"};
    constexpr ai_provider kKimi{.name = "kimi", .label = "Kimi", .family = "chat"};
    constexpr ai_provider kPerplexity{.name = "perplexity", .label = "Perplexity", .family = "chat"};
    constexpr ai_provider kAvalai{.name = "avalai", .label = "AvalAI Chat", .family = "chat"};
    constexpr ai_provider kChatgptApi{
      .name          = "chatgpt-api",
      .label         = "the OpenAI API (ChatGPT)",
      .api           = true,
      .base_url      = "https://api.openai.com/v1",
      .base_url_env  = "OPENAI_BASE_URL",
      .key_env       = "OPENAI_API_KEY",
      .model_env     = "OPENAI_MODEL",
      .default_model = "gpt-4o",
      .prompt_name   = "chatgpt",
    };
    constexpr ai_provider kClaudeApi{
      .name          = "claude-api",
      .label         = "the Claude API",
      .api           = true,
      .base_url      = "https://api.anthropic.com/v1",
      .base_url_env  = "ANTHROPIC_BASE_URL",
      .key_env       = "ANTHROPIC_API_KEY",
      .model_env     = "ANTHROPIC_MODEL",
      .default_model = "claude-sonnet-4-5-20250929",
      .prompt_name   = "claude",
    };
    constexpr ai_provider kDseekApi{
      .name          = "dseek-api",
      .label         = "the DeepSeek API",
      .api           = true,
      .base_url      = "https://api.deepseek.com/v1",
      .base_url_env  = "DEEPSEEK_BASE_URL",
      .key_env       = "DEEPSEEK_API_KEY",
      .model_env     = "DEEPSEEK_MODEL",
      .default_model = "deepseek-chat",
      .prompt_name   = "dseek",
    };
    constexpr ai_provider kGapApi{
      .name          = "gap-api",
      .label         = "the GapGPT API",
      .api           = true,
      .base_url      = "https://api.gapgpt.ir/v1",
      .base_url_env  = "GAPGPT_BASE_URL",
      .key_env       = "GAPGPT_API_KEY",
      .model_env     = "GAPGPT_MODEL",
      .default_model = "deepseek-v4.1-flash",
      .prompt_name   = "gap",
    };
    constexpr ai_provider kGeminiApi{
      .name          = "gemini-api",
      .label         = "the Gemini API",
      .api           = true,
      .base_url      = "https://generativelanguage.googleapis.com/v1beta/openai",
      .base_url_env  = "GEMINI_BASE_URL",
      .key_env       = "GEMINI_API_KEY",
      .model_env     = "GEMINI_MODEL",
      .default_model = "gemini-2.5-flash",
      .prompt_name   = "gemini",
    };
    constexpr ai_provider kGrokApi{
      .name          = "grok-api",
      .label         = "the xAI API (Grok)",
      .api           = true,
      .base_url      = "https://api.x.ai/v1",
      .base_url_env  = "XAI_BASE_URL",
      .key_env       = "XAI_API_KEY",
      .model_env     = "XAI_MODEL",
      .default_model = "grok-4",
      .prompt_name   = "grok",
    };
    constexpr ai_provider kKimiApi{
      .name          = "kimi-api",
      .label         = "the Moonshot API (Kimi)",
      .api           = true,
      .base_url      = "https://api.moonshot.cn/v1",
      .base_url_env  = "MOONSHOT_BASE_URL",
      .key_env       = "MOONSHOT_API_KEY",
      .model_env     = "MOONSHOT_MODEL",
      .default_model = "kimi-k2-0905-preview",
      .prompt_name   = "kimi",
    };
    constexpr ai_provider kPerplexityApi{
      .name          = "perplexity-api",
      .label         = "the Perplexity API",
      .api           = true,
      .base_url      = "https://api.perplexity.ai",
      .base_url_env  = "PERPLEXITY_BASE_URL",
      .key_env       = "PERPLEXITY_API_KEY",
      .model_env     = "PERPLEXITY_MODEL",
      .default_model = "sonar",
      .prompt_name   = "perplexity",
    };
    constexpr ai_provider kAvalaiApi{
      .name          = "avalai-api",
      .label         = "the AvalAI API",
      .api           = true,
      .base_url      = "https://api.avalai.ir/v1",
      .base_url_env  = "AVALAI_BASE_URL",
      .key_env       = "AVALAI_API_KEY",
      .model_env     = "AVALAI_MODEL",
      .default_model = "deepseek-chat",
      .prompt_name   = "avalai",
    };
    constexpr ai_provider kLms{
      .name         = "lms",
      .label        = "a local LM Studio server",
      .api          = true,
      .local        = true,
      .base_url_env = "LMS_BASE_URL",
      .key_env      = "LMS_API_KEY",
      .model_env    = "LMS_MODEL",
    };
    constexpr ai_provider kOpenai{
      .name         = "openai",
      .label        = "the OpenAI API",
      .api          = true,
      .base_url     = "https://api.openai.com/v1",
      .base_url_env = "OPENAI_BASE_URL",
      .key_env      = "OPENAI_API_KEY",
      .model_env    = "OPENAI_MODEL",
    };
    constexpr ai_provider kOpenrouter{
      .name          = "openrouter",
      .label         = "OpenRouter",
      .api           = true,
      .base_url      = "https://openrouter.ai/api/v1",
      .base_url_env  = "OPENROUTER_BASE_URL",
      .key_env       = "OPENROUTER_API_KEY",
      .model_env     = "OPENROUTER_MODEL",
      .default_model = "openrouter/auto-code",
    };
    constexpr ai_provider kDebate{.name = "debate", .label = "a panel of AIs"};

    node_task execute_ai_debate() {
        alias::table aliases;
        if (auto const fact = context.prior().get(fact_keys::path_alias)) {
            if (auto decoded = alias::decode(*fact)) {
                aliases = std::move(*decoded);
            }
        }
        bool const        inspect        = inspect_only(context.args());
        std::string const hidden_context = inspect ? std::string(context.text()) : aliases.hide(context.text());
        if (!inspect) {
            refuse_if_no_changes();
            if (text::strip_newlines(hidden_context).empty()) {
                throw soft_error{std::string(context.name()) + ": no chain context to send\n"};
            }
        }

        std::string answer;
        auto const  out = [](std::string_view chunk) {
            context.write_stdout(chunk);
        };
        auto const err = [](std::string_view chunk) {
            context.write_stderr(chunk);
        };
        int const status = ai::run_debate_chain(context.args(), hidden_context, answer, out, err);
        if (status != 0) {
            throw tool_error{status,
                             "ai.debate: the debate failed\n",
                             context.out(),
                             context.no_clipboard(),
                             context.input().piped()};
        }
        context.out() = std::move(answer);
        if (!inspect && !aliases.empty()) {
            context.out() = aliases.reveal(context.out());
        }
        context.published().set(fact_keys::ai_provider, kDebate.name);
        context.published().set(fact_keys::agent, "plain");
        if (!context.out().empty()) {
            context.published().set(fact_keys::ai_answer, context.out());
        }

        co_return;
    }

    std::string render_help_ai_chatgpt() {
        return render_help_ai(kChatgpt);
    }

    std::string render_help_ai_claude() {
        return render_help_ai(kClaude);
    }

    std::string render_help_ai_dseek() {
        return render_help_ai(kDseek);
    }

    std::string render_help_ai_gap() {
        return render_help_ai(kGap);
    }

    std::string render_help_ai_gemini() {
        return render_help_ai(kGemini);
    }

    std::string render_help_ai_grok() {
        return render_help_ai(kGrok);
    }

    std::string render_help_ai_kimi() {
        return render_help_ai(kKimi);
    }

    std::string render_help_ai_perplexity() {
        return render_help_ai(kPerplexity);
    }

    std::string render_help_ai_avalai() {
        return render_help_ai(kAvalai);
    }

    std::string render_help_ai_chatgpt_api() {
        return render_help_ai(kChatgptApi);
    }

    std::string render_help_ai_claude_api() {
        return render_help_ai(kClaudeApi);
    }

    std::string render_help_ai_dseek_api() {
        return render_help_ai(kDseekApi);
    }

    std::string render_help_ai_gap_api() {
        return render_help_ai(kGapApi);
    }

    std::string render_help_ai_gemini_api() {
        return render_help_ai(kGeminiApi);
    }

    std::string render_help_ai_grok_api() {
        return render_help_ai(kGrokApi);
    }

    std::string render_help_ai_kimi_api() {
        return render_help_ai(kKimiApi);
    }

    std::string render_help_ai_perplexity_api() {
        return render_help_ai(kPerplexityApi);
    }

    std::string render_help_ai_avalai_api() {
        return render_help_ai(kAvalaiApi);
    }

    std::string render_help_ai_lms() {
        return render_help_ai(kLms);
    }

    std::string render_help_ai_openai() {
        return render_help_ai(kOpenai);
    }

    std::string render_help_ai_openrouter() {
        return render_help_ai(kOpenrouter);
    }

} // namespace

namespace dana {

    namespace {

        // The entry point behind the bare provider sinks: every invocation dispatches
        // to the ordinary in-process agent node.
        node_task run_agent_prompt_node() {
            co_await agents::dispatch_agent_node();
        }

    } // namespace

} // namespace dana

namespace {

    DANA_TOOL({
      .name           = "chat.chatgpt",
      .summary        = "Send the accumulated chain context to ChatGPT and use its answer as the next context.",
      .render_help_fn = &render_help_ai_chatgpt,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_chatgpt,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.claude",
      .summary        = "Send the accumulated chain context to Claude and use its answer as the next context.",
      .render_help_fn = &render_help_ai_claude,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_claude,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.dseek",
      .summary        = "Send the accumulated chain context to DeepSeek and use its answer as the next context.",
      .render_help_fn = &render_help_ai_dseek,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_dseek,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.gap",
      .summary        = "Send the accumulated chain context to GapGPT and use its answer as the next context.",
      .render_help_fn = &render_help_ai_gap,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_gap,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.gemini",
      .summary        = "Send the accumulated chain context to Gemini and use its answer as the next context.",
      .render_help_fn = &render_help_ai_gemini,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_gemini,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.grok",
      .summary        = "Send the accumulated chain context to Grok and use its answer as the next context.",
      .render_help_fn = &render_help_ai_grok,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_grok,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.kimi",
      .summary        = "Send the accumulated chain context to Kimi and use its answer as the next context.",
      .render_help_fn = &render_help_ai_kimi,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_kimi,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.perplexity",
      .summary        = "Send the accumulated chain context to Perplexity and use its answer as the next context.",
      .render_help_fn = &render_help_ai_perplexity,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_perplexity,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.avalai",
      .summary        = "Send the accumulated chain context to AvalAI Chat and use its answer as the next context.",
      .render_help_fn = &render_help_ai_avalai,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_avalai,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name = "ai.chatgpt",
      .summary =
        "Send the accumulated chain context to the OpenAI API (ChatGPT) and use its answer as the next context.",
      .render_help_fn = &render_help_ai_chatgpt_api,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_chatgpt_api,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "ai.claude",
      .summary        = "Send the accumulated chain context to the Claude API and use its answer as the next context.",
      .render_help_fn = &render_help_ai_claude_api,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_claude_api,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name    = "ai.dseek",
      .summary = "Send the accumulated chain context to the DeepSeek API and use its answer as the next context.",
      .render_help_fn = &render_help_ai_dseek_api,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_dseek_api,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "ai.gap",
      .summary        = "Send the accumulated chain context to the GapGPT API and use its answer as the next context.",
      .render_help_fn = &render_help_ai_gap_api,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_gap_api,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "ai.gemini",
      .summary        = "Send the accumulated chain context to the Gemini API and use its answer as the next context.",
      .render_help_fn = &render_help_ai_gemini_api,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_gemini_api,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name    = "ai.grok",
      .summary = "Send the accumulated chain context to the xAI API (Grok) and use its answer as the next context.",
      .render_help_fn = &render_help_ai_grok_api,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_grok_api,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name = "ai.kimi",
      .summary =
        "Send the accumulated chain context to the Moonshot API (Kimi) and use its answer as the next context.",
      .render_help_fn = &render_help_ai_kimi_api,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_kimi_api,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name    = "ai.perplexity",
      .summary = "Send the accumulated chain context to the Perplexity API and use its answer as the next context.",
      .render_help_fn = &render_help_ai_perplexity_api,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_perplexity_api,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "ai.avalai",
      .summary        = "Send the accumulated chain context to the AvalAI API and use its answer as the next context.",
      .render_help_fn = &render_help_ai_avalai_api,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_avalai_api,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name = "ai.lms",
      .summary =
        "Send the accumulated chain context to a local LM Studio model and use its answer as the next context.",
      .render_help_fn = &render_help_ai_lms,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_lms,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name    = "ai.openai",
      .summary = "Send the accumulated chain context to the OpenAI API (or any OpenAI-compatible endpoint) and use its "
                 "answer as "
                 "the next context.",
      .render_help_fn = &render_help_ai_openai,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_openai,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "ai.openrouter",
      .summary        = "Send the accumulated chain context to OpenRouter and use its answer as the next context.",
      .render_help_fn = &render_help_ai_openrouter,
      .step_fn        = &::dana::run_agent_prompt_node,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_openrouter,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name    = "ai.debate",
      .summary = "Ask two or more AIs the same question and let them verify each other's answers, round after round.",
      .render_help_fn = &render_help_ai_debate,
      .step_fn        = &execute_ai_debate,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_debate,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "ai.reply",
      .summary        = "Reply in the last AI chat from this terminal and use its answer as the next context.",
      .render_help_fn = &render_help_ai_reply,
      .step_fn        = &execute_ai_reply,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_reply,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.reply",
      .summary        = "Reply in the last browser-chat from this terminal and use its answer as the next context.",
      .render_help_fn = &render_help_ai_reply,
      .step_fn        = &execute_ai_reply,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_reply,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.debate",
      .summary        = "Ask two or more browser-chat AIs the same question and let them verify each other's answers.",
      .render_help_fn = &render_help_ai_debate,
      .step_fn        = &execute_ai_debate,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_debate,
      .category       = dana::tool_category::ai,
    });

} // namespace
