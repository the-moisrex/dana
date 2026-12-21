#include "../agents/agent_flags.hpp"
#include "../agents/naming.hpp"
#include "../agents/nodes.hpp"
#include "../ai/cli.hpp"
#include "../ai/models.hpp"
#include "../ai/providers/registry.hpp"
#include "../ai/sink_session.hpp"
#include "../ai/state.hpp"
#include "../core/fs.hpp"
#include "../core/process.hpp"
#include "../core/state.hpp"
#include "../core/strings.hpp"
#include "../mcp/mcp_client.hpp"
#include "../runtime/alias.hpp"
#include "../runtime/ask_bridge.hpp"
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
#include "../runtime/tool_exec.hpp"
#include "../runtime/tool_registry.hpp"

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
        std::string_view prompt_name{};
    };

    std::string_view display_name(ai_provider const& provider) {
        return provider.prompt_name.empty() ? provider.name : provider.prompt_name;
    }

    std::string prompt_name(ai_provider const& provider) {
        return std::string(provider.family) + "." + std::string(display_name(provider));
    }

    // The provider writes to a pipe when it runs as a sink, so its stdout is
    // display-only: rich Markdown frames (or --json events) must never reach the
    // clipboard or the next prompt. `bin/ai --context-file` carries the plain
    // answer out of band; the file is removed on every path, success or failure.
    class answer_file {
      public:
        answer_file() : path_(make_path()) {}

        ~answer_file() {
            remove();
        }

        answer_file(answer_file const&)            = delete;
        answer_file& operator=(answer_file const&) = delete;

        [[nodiscard]] std::filesystem::path const& path() const {
            return path_;
        }

        // The answer written so far, or `nullopt` when the tool never created the
        // file (a pre-flight failure, --print-prompt, …). Followed by a best-effort
        // unlink so no answer is left behind.
        [[nodiscard]] std::optional<std::string> take() {
            std::error_code ec;
            bool const      present = std::filesystem::is_regular_file(path_, ec);
            std::string     text    = present ? read_file(path_) : std::string{};
            remove();
            if (!present) {
                return std::nullopt;
            }
            return text;
        }

      private:
        static std::filesystem::path make_path() {
            static std::atomic<unsigned> counter{0};
            std::error_code              ec;
            auto                         dir = std::filesystem::temp_directory_path(ec);
            if (ec) {
                dir = std::filesystem::current_path(ec);
            }
            std::string const name = "prompt-ai-" + std::to_string(static_cast<std::int64_t>(::getpid())) + "-" +
                                     std::to_string(counter.fetch_add(1, std::memory_order_relaxed)) + ".txt";
            return dir / name;
        }

        void remove() {
            std::error_code ec;
            std::filesystem::remove(path_, ec);
        }

        std::filesystem::path path_;
    };

    // The child's stdout/stderr are pipes, so a renderer cannot measure the
    // terminal prompt forwards to. Pass the size read from the real one.
    void add_terminal_size(std::vector<std::string>& argv) {
        winsize size{};
        if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) != 0) {
            return;
        }
        if (size.ws_col != 0) {
            argv.emplace_back("--width=" + std::to_string(size.ws_col));
        }
        if (size.ws_row != 0) {
            argv.emplace_back("--height=" + std::to_string(size.ws_row));
        }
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
    // step leaves behind (`.spp X .verify .ai.*`, `.files X .verify .chat.*`).
    void refuse_if_no_changes(basic_context const& v) {
        if (auto const flag = v.prior().get(fact_keys::no_changes); flag && !flag->empty()) {
            throw soft_error{std::string(v.name()) + ": no changes to verify; nothing to send\n"};
        }
    }

    void render_help_ai_debate(std::ostream& out) {
        out << "Usage: prompt <other prompts...> .ai.debate PROVIDER PROVIDER [PROVIDER...] [DEBATE-OPTIONS]\n"
            << "       prompt .ai.debate PROVIDER PROVIDER [PROVIDER...] [DEBATE-OPTIONS]\n"
            << "\n"
            << "Ask two or more AIs the same question, then let each verify the previous answer:\n"
            << "the first answer is passed to the next AI as \"Another AI said: …\" with a\n"
            << "verification request, and every later turn carries the newest answer around the\n"
            << "ring. Each AI keeps its own conversation, so later turns only carry the other\n"
            << "AI's latest answer.\n"
            << "\n"
            << "The prompt is a sink: it waits until every prompt before it has run, sends their\n"
            << "combined text to the panel as the question, and (by default) replaces the\n"
            << "running context with the last answer. Sinks may appear anywhere in a chain.\n"
            << "\n"
            << "Providers: chatgpt, claude, grok, deepseek (dseek), gap, kimi, perplexity (pplx),\n"
            << "avalai, gemini (browser sessions) — plus their API variants chatgpt-api,\n"
            << "claude-api, dseek-api, gap-api, gemini-api, grok-api, kimi-api, perplexity-api\n"
            << "and avalai-api, and the other API providers lms (lmstudio, a local LM Studio\n"
            << "server), openai (oai, OPENAI_API_KEY) and openrouter (OPENROUTER_API_KEY) — in\n"
            << "the order they should speak.\n"
            << "\n";
        render_sink_help(out);
        out << "\n"
            << "Debate options (passed to ai.debate):\n"
            << "  --rounds N                  Full passes through the providers (default: 2)\n"
            << "  --until-agree               Stop after a pass in which every AI votes AGREE\n"
            << "  --instruction TEXT          Verification request appended to every turn\n"
            << "  --no-instruction            Relay the answer with no verification request\n"
            << "  --context last|all          Last answer (default) or the labelled transcript\n"
            << "  --transcript                Same as --context all\n"
            << "  -c, --continue              Continue each provider's last debate chat\n"
            << "  --new                       Start fresh chats and forget the saved debate\n"
            << "  -m, --model PROVIDER=MODEL  Pick one provider's model (repeatable)\n"
            << "  -s, --system TEXT           System / custom instructions for every provider\n"
            << "  -f, --file PATH             Attach a local file to each first turn (repeatable)\n"
            << "  --prompt-file               Force uploading the prompt as a text file\n"
            << "  --no-prompt-file            Never upload the prompt as a text file\n"
            << "  --prompt-limit BYTES        Override each provider's prompt-file threshold\n"
            << "  --base-url URL              API root for the API providers\n"
            << "  --api-key KEY               API key for the API providers\n"
            << "  --param KEY=VALUE           Extra request parameter for them (repeatable)\n"
            << "  --show-thinking             Show the models' reasoning on stderr\n"
            << "  --no-thinking               Hide the models' reasoning\n"
            << "  --json                      Emit one JSON event per line (provider/round tags)\n"
            << "  --raw                       Print only the answers\n"
            << "  --tty                       Render as if stdout/stderr were terminals\n"
            << "  --copy                      Copy the chosen context to the clipboard\n"
            << "  --timeout SECONDS           Per-request timeout (default: 600)\n"
            << "  --print-prompt              Print the first turn and template, then exit\n"
            << "  --print-session             Show each provider's session and exit\n"
            << "  --list                      List the available providers and exit\n"
            << "  -h, --help                  Show this help message\n"
            << "\n"
            << "Notes:\n"
            << "  - Use a preceding .note (or --system) for instructions; positional prompt text\n"
            << "    is rejected because stdin carries the question.\n"
            << "  - Every web provider needs a signed-in browser session; the API providers\n"
            << "    need their endpoint / API key instead. Sessions are loaded up front, before\n"
            << "    the first turn.\n"
            << "  - The final answer (or --context all) becomes the chain context and clipboard.\n"
            << "    Chain .save after the sink to keep it, or .chat.kimi to summarise the debate.\n"
            << "  - Every debate saves the panel's chats under $XDG_STATE_HOME/ai/; -c resumes\n"
            << "    the last debate between the same providers and --new discards it.\n";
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

    // A direct `.reply`/`.ai.reply` in a TUI session carries the last actor in
    // `DANA_REPLY_ACTOR`; use it to infer the provider when no chain fact does.
    std::optional<std::string> provider_from_reply_actor() {
        char const* const raw = std::getenv("DANA_REPLY_ACTOR");
        if (raw == nullptr || *raw == '\0') {
            return std::nullopt;
        }
        std::string_view const actor(raw);
        if (actor.starts_with("ai.") || actor.starts_with("chat.")) {
            auto const parsed = agents::parse_agent_prompt(actor);
            if (!parsed.provider.empty()) {
                std::string const qualified =
                  std::string(agents::to_string(parsed.mode)) + "." + std::string(parsed.provider);
                if (auto const canonical = canonical_provider(qualified)) {
                    return canonical;
                }
            }
        }
        return canonical_provider(actor);
    }

    std::optional<std::string> reply_answer_from_env() {
        std::string answer;
        if (char const* const path = std::getenv("DANA_REPLY_ANSWER_FILE"); path != nullptr && *path != '\0') {
            std::ifstream stream(path, std::ios::binary);
            if (stream) {
                answer.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
            }
        }
        if (answer.empty()) {
            if (char const* const raw = std::getenv("DANA_REPLY_ANSWER"); raw != nullptr && *raw != '\0') {
                answer = raw;
            }
        }
        if (answer.empty()) {
            return std::nullopt;
        }
        return answer;
    }

    bool native_ai_provider(std::string_view name) {
        if (agents::legacy_external_tool_forced()) {
            return false;
        }
        return ai::canonical_provider(name).has_value();
    }

    // The API providers run in-process: no child process, no context-file side
    // channel. The styled/JSON stream still goes to the terminal through
    // write_stdout/write_stderr, and the plain answer replaces out() afterwards, so
    // the chain and clipboard never see frames.
    void
    execute_ai_native(basic_context& v, std::string_view provider, text::string_views args, std::string_view context) {
        auto setup = ai::prepare_sink(provider, args);
        if (setup.options.print_prompt) {
            v.out() = std::string(context);
            return;
        }
        if (setup.options.list) {
            v.out() = ai::list_models_text(*setup.instance, setup.options);
            return;
        }
        if (setup.options.print_session) {
            v.out() = ai::session_report_text(*setup.instance, setup.options);
            return;
        }

        auto session = ai::open_sink_session(std::move(setup));
        ask_bridge::model(session.canonical, session.chat->model());
        ai::turn_options turn = ai::make_turn_options(session.options, *session.chat);
        turn.on_event         = [](ai::stream_event const& event) {
            if (event.kind == ai::event_kind::thinking) {
                ask_bridge::thinking(event.text);
            } else if (event.kind == ai::event_kind::usage) {
                ask_bridge::usage(event.data);
            }
        };

        auto out = [&v](std::string_view chunk) {
            v.write_stdout(chunk);
        };
        auto err = [&v](std::string_view chunk) {
            v.write_stderr(chunk);
        };
        auto const outcome = ai::run_turn(*session.chat, *session.instance, std::string(context), turn, out, err);
        v.out()            = outcome.answer;

        if (outcome.status == 0) {
            ai::save_sink_state(session);
            v.published().set(fact_keys::ai_provider, provider);
            if (!v.out().empty()) {
                v.published().set(fact_keys::ai_answer, v.out());
            }
            return;
        }
        throw tool_error{1,
                         "ai." + std::string(provider) + ": the turn failed\n",
                         v.out(),
                         v.no_clipboard(),
                         v.input().piped()};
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

    void
    execute_ai_argv(basic_context& v, std::string_view provider, text::string_views args, std::string_view context) {
        // A `.paths.hide` earlier in the chain published the mapping: hide what the
        // model reads, reveal what the user gets back. `--print-prompt` must show
        // exactly what would be sent, so it keeps the hidden form.
        alias::table aliases;
        if (auto const fact = v.prior().get(fact_keys::path_alias)) {
            if (auto decoded = alias::decode(*fact)) {
                aliases = std::move(*decoded);
            }
        }
        bool const        inspect        = inspect_only(args);
        std::string const hidden_context = inspect ? std::string(context) : aliases.hide(context);

        if (!inspect) {
            refuse_if_no_changes(v);
            if (text::strip_newlines(hidden_context).empty()) {
                throw soft_error{std::string(v.name()) + ": no chain context to send\n"};
            }
        }

        if (native_ai_provider(provider)) {
            execute_ai_native(v, provider, args, hidden_context);
            if (!inspect && !aliases.empty()) {
                v.out() = aliases.reveal(v.out());
                if (!v.out().empty()) {
                    v.published().set(fact_keys::ai_answer, v.out());
                }
            }
            return;
        }
        std::string const tool_name = "ai." + std::string(provider);
        auto const        tool      = fs::bin_tool(tool_name, v.env().exe_path, v.env().git_root);
        if (tool.empty() || !std::filesystem::exists(tool)) {
            throw soft_error{"ai." + std::string(provider) + ": " + tool_name + " not found\n"};
        }

        std::vector<std::string> argv;
        argv.reserve(args.size() + 5);
        argv.push_back(tool.string());
        // The chain context is stdin. This flag makes bin/ai reject positional
        // prompt text instead of silently ignoring the context.
        argv.emplace_back("--stdin-only");
        // We forward the bytes to the real terminal, so render for one.
        if (::isatty(STDOUT_FILENO) != 0) {
            argv.emplace_back("--tty");
            add_terminal_size(argv);
        }
        bool const  chainable = !inspect_only(args);
        answer_file answer;
        if (chainable) {
            argv.emplace_back("--context-file=" + answer.path().string());
        }
        // Mirror every prompt-driven chat under its terminal, so `.ai.reply` can
        // continue exactly the one this terminal used. The debate tool mirrors its
        // participants itself and has no such flag.
        if (provider != "debate") {
            argv.emplace_back("--terminal-scope=" + terminal::scope(terminal::current()));
        }
        for (std::string_view const arg : args) {
            if (arg == "-i" || arg == "--interactive") {
                throw usage_error{"ai." + std::string(provider) +
                                  ": -i/--interactive cannot be used in a prompt chain; run it directly\n"};
            }
            argv.emplace_back(arg);
        }

        auto const result = run_sink_tool(v, std::move(argv), hidden_context, std::chrono::milliseconds{0});

        if (chainable) {
            // The styled stream already reached the terminal; the chain context and
            // the clipboard take the plain answer instead. An empty answer still
            // replaces the (styled) stream, so no frames leak onward.
            if (auto plain = answer.take()) {
                v.out() = std::move(*plain);
            }
        }

        if (result.exit_code != 0 || result.timed_out) {
            int code = 1;
            if (!result.timed_out && result.exit_code > 0) {
                code = result.exit_code;
            }
            std::string message = "ai." + std::string(provider) + ": ";
            if (result.timed_out) {
                message += "timed out\n";
            } else {
                message += "exited with status " + std::to_string(result.exit_code) + "\n";
            }
            throw tool_error{code, std::move(message), v.out(), v.no_clipboard(), v.input().piped()};
        }

        if (chainable) {
            // Facts for a later `.ai.reply` in the same chain: which provider just
            // answered, and the answer it already holds. The answer is revealed so
            // it matches the (revealed) chain context `.ai.reply` compares against.
            if (!aliases.empty()) {
                v.out() = aliases.reveal(v.out());
            }
            v.published().set(fact_keys::ai_provider, provider);
            v.published().set(fact_keys::agent, "plain");
            if (!v.out().empty()) {
                v.published().set(fact_keys::ai_answer, v.out());
            }
        }
    }

    void execute_ai(basic_context& v, std::string_view provider) {
        execute_ai_argv(v, provider, v.args(), v.text());
    }

    // `.ai.reply`: continue the chat this terminal talked to last (or the one the
    // previous AI sink in this chain started), sending only the newly appended
    // text. Provider options are forwarded unchanged; `-c` and `--reply` are ours.
    void execute_ai_reply_impl(basic_context& v) {
        std::string const             prefix = "ai.reply: ";
        std::string                   provider;
        bool                          global = false;
        std::vector<std::string_view> forward;

        for (std::size_t i = 0; i < v.args().size(); ++i) {
            std::string_view const arg = v.args()[i];
            if (arg == "--provider") {
                if (i + 1 >= v.args().size()) {
                    throw usage_error{prefix + "--provider needs a name\n"};
                }
                provider = std::string(v.args()[++i]);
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

        facts prior = v.prior();
        // The TUI exports the previous answer when a direct reply token runs in
        // a fresh child process; use it to drop the duplicated context prefix.
        std::string env_answer;
        if (!prior.get(fact_keys::ai_answer)) {
            if (auto const answer = reply_answer_from_env()) {
                env_answer = *answer;
                prior.set(fact_keys::ai_answer, env_answer);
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
        std::string_view context = v.text();
        if (auto const previous = prior.get(fact_keys::ai_answer)) {
            std::string_view answer = *previous;
            while (!answer.empty() && (answer.back() == '\n' || answer.back() == '\r')) {
                answer.remove_suffix(1);
            }
            auto const is_space = [](char c) {
                return c == '\n' || c == '\r' || c == ' ' || c == '\t';
            };
            if (!answer.empty() && context.starts_with(answer)) {
                std::string_view rest = context.substr(answer.size());
                if (rest.empty() || is_space(rest.front())) {
                    while (!rest.empty() && is_space(rest.front())) {
                        rest.remove_prefix(1);
                    }
                    context = rest;
                }
            }
        }
        if (context.empty()) {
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
        execute_ai_argv(v, provider, args, context);
    }

    static node_task execute_ai_reply(basic_context& ctx) {
        execute_ai_reply_impl(ctx);
        co_return;
    }

    // The API providers speak an OpenAI-compatible HTTP API, so they have no
    // browser session, no upload endpoint and no prompt-file fallback: the flags
    // are the endpoint, the key and the raw inference parameters.
    void render_api_provider_options(std::ostream& out, ai_provider const& provider) {
        out << "Provider options (passed to " << prompt_name(provider) << "):\n"
            << "  -f, --file PATH             Attach a local file to the first message: text is\n"
            << "                              inlined, images become data URLs (repeatable)\n"
            << "  -m, --model NAME            Model id (default: $" << provider.model_env;
        if (!provider.default_model.empty()) {
            out << ", else " << provider.default_model;
        }
        if (provider.local) {
            out << ", else the first chat model the server lists";
        }
        out << ")\n"
            << "  -s, --system TEXT           System / custom instructions\n"
            << "  -c, --continue              Continue the last conversation with this provider\n"
            << "  --new                       Start a fresh conversation\n"
            << "  --base-url URL              API root (default: $" << provider.base_url_env;
        if (provider.local) {
            out << ", then the cached\n"
                << "                              endpoint, then the usual local ports)\n";
        } else {
            out << ", then\n"
                << "                              " << provider.base_url << ")\n";
        }
        out << "  --api-key KEY               API key (default: $" << provider.key_env << ")\n"
            << "  --param KEY=VALUE           Extra request parameter, e.g. temperature=0.2 (repeatable)\n"
            << "  --show-thinking             Show the model's reasoning on stderr\n"
            << "  --no-thinking               Hide the model's reasoning\n"
            << "  --json                      Emit one JSON event per line\n"
            << "  --raw                       Print only the answer text\n"
            << "  --tty                       Render as if stdout/stderr were terminals (pipe-friendly)\n"
            << "  --copy                      Copy the answer to the clipboard\n"
            << "  --timeout SECONDS           Request timeout (default: 600)\n"
            << "  --print-prompt              Print the prompt that would be sent and exit\n"
            << "  --print-session             Show the endpoint, model and reachability, then exit\n"
            << "  --list                      List the available providers and models, then exit\n"
            << "  -h, --help                  Show this help message\n"
            << "\n"
            << "Notes:\n"
            << "  - Use a preceding .note (or --system) for instructions; positional prompt text\n"
            << "    is rejected because stdin carries the chain context.\n"
            << "  - The model's reasoning stays on stderr and is never part of the chain context.\n"
            << "  - There is no browser session and no upload endpoint: -f files are inlined\n"
            << "    into the message, --prompt-file is refused, and an oversized prompt is sent\n"
            << "    inline (raise the model's context length instead).\n";
        if (provider.local) {
            out << "  - LM Studio must be running its local server (`lms server start`, or\n"
                << "    Developer → Local Server). The endpoint comes from --base-url, $" << provider.base_url_env
                << ", the\n"
                << "    cached one, then the usual local ports, then `lms status`.\n";
        } else {
            out << "  - Any OpenAI-compatible endpoint works (OpenRouter, Groq, vLLM): set $" << provider.base_url_env
                << "\n"
                << "    to its API root and $OPENAI_MODEL to its model id.\n";
        }
        out << "  - --show-context prints the source prompts in the final output; --print-prompt\n"
            << "    prints exactly what this sink receives.\n";
    }

    void render_help_ai_reply(std::ostream& out) {
        out << "Usage: prompt <other prompts...> .ai.reply [PROVIDER] [--provider NAME] [--any] [SINK-OPTIONS] "
               "[PROVIDER-OPTIONS]\n"
            << "       prompt .ai.reply [PROVIDER] [--provider NAME] [--any] [SINK-OPTIONS] [PROVIDER-OPTIONS]\n"
            << "\n"
            << "Reply in the AI chat this terminal talked to last and use its answer as the new\n"
            << "chain context, e.g. after `.chat.gap`:\n"
            << "  prompt .note \"implement it; switch to build mode\" .ai.reply\n"
            << "\n"
            << "The provider is inferred: an explicit PROVIDER/--provider, else the AI sink\n"
            << "earlier in the same chain, else the chat this terminal sent last (read from the\n"
            << "per-terminal state bin/ai keeps). `--any` reads the globally newest chat. Every\n"
            << "provider option is forwarded as the sink would receive it; the `-c` and\n"
            << "`--reply` state flags are supplied for you.\n"
            << "\n";
        render_sink_help(out);
        out << "\n"
            << "Reply options:\n"
            << "  PROVIDER, --provider NAME  Use this provider: chatgpt, claude, dseek, gap, gemini, grok,\n"
            << "                             kimi, perplexity, avalai, chatgpt-api, claude-api,\n"
            << "                             dseek-api, gap-api, gemini-api, grok-api, kimi-api,\n"
            << "                             perplexity-api, avalai-api, lms, openai, openrouter\n"
            << "  --any, --global            Use the globally newest chat instead of this terminal's\n"
            << "  --here                     Require this terminal (the default)\n"
            << "  -h, --help                 Show this help message\n"
            << "\n"
            << "Notes:\n"
            << "  - Chained right after an AI sink, the previous answer is dropped from the\n"
            << "    message: only the text appended after it (usually a `.note`) is sent.\n"
            << "  - All provider options are accepted (`-m`, `-s`, `-f`, `--new`, `--show-thinking`,\n"
            << "    `--print-session`, …); see the sink's `--help`.\n"
            << "  - This continues the single-provider chats. When the last chat here was a\n"
            << "    debate, name a provider (`.ai.reply grok`) to continue its side.\n"
            << "\n"
            << "Examples:\n"
            << "  prompt .note \"implement it\" .ai.reply\n"
            << "  prompt ... .plan .chat.gap .note \"impl it; switch to build mode\" .ai.reply\n"
            << "  prompt .note \"continue on a smaller model\" .ai.reply --provider dseek -m deepseek-chat\n"
            << "  prompt .last.ai .note \"compare with the above\" .ai.reply\n";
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

    void render_help_ai(std::ostream& out, ai_provider const& provider) {
        std::string const name = prompt_name(provider);
        out << "Usage: prompt <other prompts...> ." << name << " [SINK-OPTIONS] [PROVIDER-OPTIONS]\n"
            << "       prompt ." << name << " [SINK-OPTIONS] [PROVIDER-OPTIONS]\n"
            << "\n"
            << "Send the accumulated chain context to " << provider.label
            << " and use the answer as the new chain context.\n"
            << "\n"
            << "The prompt is a sink: it waits until every prompt before it has run, sends their\n"
            << "combined text to " << provider.label << ", and (by default) replaces the running\n"
            << "context with its answer. Sinks may appear anywhere in a chain.\n"
            << "\n";
        render_sink_help(out);
        out << "\n";
        if (provider.api) {
            render_api_provider_options(out, provider);
            return;
        }
        out << "Provider options (passed to " << name << "):\n"
            << "  -f, --file PATH             Upload and attach a local file (repeatable)\n"
            << "  --prompt-file               Force uploading the prompt as a text file\n"
            << "  --no-prompt-file            Never upload the prompt as a text file\n"
            << "  --prompt-limit BYTES        Override the automatic prompt-file threshold\n"
            << "  -m, --model NAME            Provider model\n"
            << "  -s, --system TEXT           System / custom instructions\n"
            << "  -c, --continue              Continue the last conversation with this provider\n"
            << "  --new                       Start a fresh conversation\n"
            << "  --show-thinking             Show the model's reasoning on stderr\n"
            << "  --no-thinking               Hide the model's reasoning\n"
            << "  --json                      Emit one JSON event per line\n"
            << "  --raw                       Print only the answer text\n"
            << "  --tty                       Render as if stdout/stderr were terminals (pipe-friendly)\n"
            << "  --copy                      Copy the answer to the clipboard\n"
            << "  --timeout SECONDS           Request timeout (default: 600)\n"
            << "  --print-prompt              Print the prompt that would be sent and exit\n"
            << "  --list                      List available providers and exit\n"
            << "  --print-session             Show the browser session that would be used\n"
            << "  -h, --help                  Show this help message\n"
            << "\n"
            << "Notes:\n"
            << "  - Use a preceding .note (or --system) for instructions; positional prompt text\n"
            << "    is rejected because stdin carries the chain context.\n"
            << "  - The model's reasoning stays on stderr and is never part of the chain context.\n"
            << "  - --show-context prints the source prompts in the final output; --print-prompt\n"
            << "    prints exactly what this sink receives.\n";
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

    void execute_ai_debate_impl(basic_context& v) {
        execute_ai(v, kDebate.name);
    }

    static node_task execute_ai_debate(basic_context& ctx) {
        execute_ai_debate_impl(ctx);
        co_return;
    }

    void render_help_ai_chatgpt(std::ostream& out) {
        render_help_ai(out, kChatgpt);
    }

    void render_help_ai_claude(std::ostream& out) {
        render_help_ai(out, kClaude);
    }

    void render_help_ai_dseek(std::ostream& out) {
        render_help_ai(out, kDseek);
    }

    void render_help_ai_gap(std::ostream& out) {
        render_help_ai(out, kGap);
    }

    void render_help_ai_gemini(std::ostream& out) {
        render_help_ai(out, kGemini);
    }

    void render_help_ai_grok(std::ostream& out) {
        render_help_ai(out, kGrok);
    }

    void render_help_ai_kimi(std::ostream& out) {
        render_help_ai(out, kKimi);
    }

    void render_help_ai_perplexity(std::ostream& out) {
        render_help_ai(out, kPerplexity);
    }

    void render_help_ai_avalai(std::ostream& out) {
        render_help_ai(out, kAvalai);
    }

    void render_help_ai_chatgpt_api(std::ostream& out) {
        render_help_ai(out, kChatgptApi);
    }

    void render_help_ai_claude_api(std::ostream& out) {
        render_help_ai(out, kClaudeApi);
    }

    void render_help_ai_dseek_api(std::ostream& out) {
        render_help_ai(out, kDseekApi);
    }

    void render_help_ai_gap_api(std::ostream& out) {
        render_help_ai(out, kGapApi);
    }

    void render_help_ai_gemini_api(std::ostream& out) {
        render_help_ai(out, kGeminiApi);
    }

    void render_help_ai_grok_api(std::ostream& out) {
        render_help_ai(out, kGrokApi);
    }

    void render_help_ai_kimi_api(std::ostream& out) {
        render_help_ai(out, kKimiApi);
    }

    void render_help_ai_perplexity_api(std::ostream& out) {
        render_help_ai(out, kPerplexityApi);
    }

    void render_help_ai_avalai_api(std::ostream& out) {
        render_help_ai(out, kAvalaiApi);
    }

    void render_help_ai_lms(std::ostream& out) {
        render_help_ai(out, kLms);
    }

    void render_help_ai_openai(std::ostream& out) {
        render_help_ai(out, kOpenai);
    }

    void render_help_ai_openrouter(std::ostream& out) {
        render_help_ai(out, kOpenrouter);
    }

} // namespace

namespace dana {

    // The entry point behind the bare provider sinks. It preserves the legacy
    // external `bin/ai.<provider>` path for the offline sink/reply tests; every
    // other invocation dispatches to the ordinary agent node.
    node_task run_agent_prompt_node(basic_context& ctx) {
        auto const parsed = agents::parse_agent_prompt(ctx.name());
        if (agents::legacy_external_tool_forced() && !parsed.agent_explicit && !parsed.provider.empty()) {
            execute_ai(ctx, canonical_for_mode(parsed.mode, parsed.provider));
            co_return;
        }
        co_await agents::dispatch_agent_node(ctx);
    }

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
