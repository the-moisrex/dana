#include "../agents/agent.hpp"
#include "../ai/agent_loop.hpp"
#include "../ai/cli.hpp"
#include "../ai/models.hpp"
#include "../ai/providers/registry.hpp"
#include "../ai/sink_session.hpp"
#include "../ai/state.hpp"
#include "../core/fs.hpp"
#include "../core/process.hpp"
#include "../core/strings.hpp"
#include "../mcp/client.hpp"
#include "../runtime/alias.hpp"
#include "../runtime/catalog_snapshot.hpp"
#include "../runtime/completion.hpp"
#include "../runtime/diagnostics.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/prompt_registry.hpp"
#include "../runtime/signals.hpp"
#include "../runtime/sink.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/terminal.hpp"
#include "../runtime/tool_call.hpp"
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
#include <functional>
#include <optional>
#include <ostream>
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

    // The web/chat loop keeps a conservative turn cap because the site owns its
    // history and Dana cannot compact it. Native API loops are unlimited.
    constexpr int kChatMaxTurns = 25;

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
    void refuse_if_no_changes(view const& v) {
        if (auto const flag = v.prior.get(keys::no_changes); flag && !flag->empty()) {
            throw soft_error{std::string(v.name) + ": no changes to verify; nothing to send\n"};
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

    // The state directory `bin/ai/state.py` uses, so `.ai.reply` finds the same
    // per-terminal marker the provider just wrote.
    std::filesystem::path ai_state_directory() {
        if (char const* xdg = std::getenv("XDG_STATE_HOME"); xdg != nullptr && *xdg != '\0') {
            return std::filesystem::path(xdg) / "ai";
        }
        if (char const* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
            return std::filesystem::path(home) / ".local" / "state" / "ai";
        }
        return {};
    }

    // The provider that talked most recently (this terminal, or globally).
    std::optional<std::string> last_ai_provider(bool global) {
        auto dir = ai_state_directory();
        if (dir.empty()) {
            return std::nullopt;
        }
        if (!global) {
            dir /= "terminals";
            dir /= terminal::scope(terminal::current());
        }
        std::string text = read_file(dir / "last");
        while (
          !text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ' || text.back() == '\t'))
        {
            text.pop_back();
        }
        if (text.empty()) {
            return std::nullopt;
        }
        return text;
    }

    constexpr std::array<std::string_view, 21> kReplyProviders{
      "chatgpt",    "claude",   "dseek",          "gap",        "gemini",    "grok",    "kimi",
      "perplexity", "avalai",   "chatgpt-api",    "claude-api", "dseek-api", "gap-api", "gemini-api",
      "grok-api",   "kimi-api", "perplexity-api", "avalai-api", "lms",       "openai",  "openrouter",
    };

    std::optional<std::string> canonical_provider(std::string_view name) {
        return ai::canonical_provider(name);
    }

    bool native_ai_provider(std::string_view name) {
        // `PROMPT_AI_TOOL=1` keeps the legacy external `bin/ai.<provider>` path
        // available (the offline sink/reply tests use it to inject stubs).
        if (char const* forced = std::getenv("PROMPT_AI_TOOL");
            forced != nullptr && *forced != '\0' && std::string_view(forced) != "0")
        {
            return false;
        }
        return ai::canonical_provider(name).has_value();
    }

    // The API providers run in-process: no child process, no context-file side
    // channel. The styled/JSON stream still goes to the terminal through
    // write_stdout/write_stderr, and the plain answer replaces r.out afterwards, so
    // the chain and clipboard never see frames.
    void execute_ai_native(
      view const&        v,
      result&            r,
      std::string_view   provider,
      text::string_views args,
      std::string_view   context) {
        auto setup = ai::prepare_sink(provider, args);
        if (setup.options.print_prompt) {
            r.out = std::string(context);
            return;
        }
        if (setup.options.list) {
            r.out = ai::list_models_text(*setup.instance, setup.options);
            return;
        }
        if (setup.options.print_session) {
            r.out = ai::session_report_text(*setup.instance, setup.options);
            return;
        }

        auto             session = ai::open_sink_session(std::move(setup));
        ai::turn_options turn    = ai::make_turn_options(session.options, *session.chat);

        auto out = [&v, &r](std::string_view chunk) {
            write_stdout(v, r, chunk);
        };
        auto err = [&v, &r](std::string_view chunk) {
            write_stderr(v, r, chunk);
        };
        auto const outcome = ai::run_turn(*session.chat, *session.instance, std::string(context), turn, out, err);
        r.out              = outcome.answer;

        if (outcome.status == 0) {
            ai::save_sink_state(session);
            r.published.set(keys::ai_provider, provider);
            if (!r.out.empty()) {
                r.published.set(keys::ai_answer, r.out);
            }
            return;
        }
        throw prompt_error{1,
                           "ai." + std::string(provider) + ": the turn failed\n",
                           r.out,
                           r.no_clipboard,
                           v.in.piped()};
    }

    // ---- `.ai.loop`: the agentic tool loop ------------------------------------


    // A loop flag is either `--flag value` or `--flag=value`. `value` is empty for
    // the first form, which means "read the next argument".
    struct flag_match {
        bool             hit = false;
        std::string_view value;
    };

    flag_match match_flag(std::string_view arg, std::string_view flag) {
        if (arg == flag) {
            return {.hit = true, .value = {}};
        }
        if (arg.size() > flag.size() && arg.starts_with(flag) && arg[flag.size()] == '=') {
            return {.hit = true, .value = arg.substr(flag.size() + 1)};
        }
        return {};
    }

    struct loop_cli {
        ai::agent_loop_options        loop;
        bool                          max_turns_set = false;
        bool                          yes           = false;
        bool                          print_prompt  = false;
        bool                          read_only     = false;
        bool                          agents        = false;
        bool                          real_paths    = false;
        bool                          any           = false;
        bool                          show_tools    = false;
        bool                          no_tools      = false;
        std::size_t                   tool_preview  = 12;
        std::string                   tools;
        std::string                   provider;
        std::string                   agent = "build";
        std::string                   fallback_model;
        std::string                   verify_command;
        std::vector<std::string_view> forward;
        // MCP: connect to the configured servers before building the catalog.
        // Empty `mcp_servers` with `mcp` set means every configured server.
        bool                     mcp = false;
        std::vector<std::string> mcp_servers;
    };

    std::size_t parse_positive(std::string_view flag, std::string_view text) {
        std::size_t value    = 0;
        auto const [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (ec != std::errc{} || ptr != text.data() + text.size() || value == 0) {
            throw usage_error{"ai.loop: " + std::string(flag) + " needs a positive number\n"};
        }
        return value;
    }

    // Like `parse_positive`, but 0 is allowed (`--max-turns 0` = unlimited).
    std::size_t parse_non_negative(std::string_view flag, std::string_view text) {
        std::size_t value    = 0;
        auto const [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (ec != std::errc{} || ptr != text.data() + text.size()) {
            throw usage_error{"ai.loop: " + std::string(flag) + " needs a non-negative number\n"};
        }
        return value;
    }

    // `.ai.loop [PROVIDER]` and the `.ai.<provider>.loop` aliases: the provider is
    // the name baked into the registration, or the first bare argument.
    std::string provider_from_name(std::string_view name) {
        constexpr std::string_view suffix = ".loop";
        if (!name.ends_with(suffix)) {
            return {};
        }
        std::string_view body = name.substr(0, name.size() - suffix.size());
        if (body.starts_with("ai.") || body.starts_with("chat.")) {
            return std::string(body);
        }
        return {};
    }

    loop_cli parse_loop_args(view const& v) {
        loop_cli cli;
        cli.provider = provider_from_name(v.name);

        std::size_t i = 0;
        if (cli.provider.empty() && !v.args.empty()) {
            std::string_view const first = v.args[0];
            if (!first.empty() && first.front() != '-') {
                if (auto const canonical = canonical_provider(first)) {
                    cli.provider = *canonical;
                    i            = 1;
                }
            }
        }

        auto take_value = [&](std::string_view flag) -> std::string_view {
            if (i + 1 >= v.args.size()) {
                throw usage_error{"ai.loop: " + std::string(flag) + " needs a value\n"};
            }
            return v.args[++i];
        };

        for (; i < v.args.size(); ++i) {
            std::string_view const arg = v.args[i];
            // Separate `if`s with `continue` rather than one `else if` chain: an
            // init-statement per branch would shadow the previous one (-Wshadow),
            // and assigning inside the condition is bugprone.
            auto match_value           = [&](std::string_view flag) -> std::optional<std::string_view> {
                auto const m = match_flag(arg, flag);
                if (!m.hit) {
                    return std::nullopt;
                }
                return m.value.empty() ? take_value(flag) : m.value;
            };

            if (auto value = match_value("--max-turns")) {
                cli.loop.max_turns = static_cast<int>(parse_non_negative("--max-turns", *value));
                cli.max_turns_set  = true;
                continue;
            }
            if (auto value = match_value("--max-calls")) {
                cli.loop.max_calls_per_turn = parse_positive("--max-calls", *value);
                continue;
            }
            if (auto value = match_value("--tool-head")) {
                cli.loop.tool_head_lines = parse_positive("--tool-head", *value);
                continue;
            }
            if (auto value = match_value("--tool-bytes")) {
                cli.loop.tool_max_bytes = parse_positive("--tool-bytes", *value);
                continue;
            }
            if (auto value = match_value("--context-tokens")) {
                cli.loop.context_tokens = parse_positive("--context-tokens", *value);
                continue;
            }
            if (auto value = match_value("--reserve-tokens")) {
                cli.loop.reserved_completion = parse_positive("--reserve-tokens", *value);
                continue;
            }
            if (auto value = match_value("--tool-preview")) {
                cli.tool_preview = parse_positive("--tool-preview", *value);
                continue;
            }
            if (auto value = match_value("--verify")) {
                cli.verify_command = std::string(*value);
                continue;
            }
            if (auto value = match_value("--tools")) {
                cli.tools = std::string(*value);
                continue;
            }
            if (auto value = match_value("--agent")) {
                cli.agent = std::string(*value);
                continue;
            }
            if (auto value = match_value("--provider")) {
                cli.provider = std::string(*value);
                continue;
            }
            if (auto value = match_value("--fallback-model")) {
                cli.fallback_model = std::string(*value);
                continue;
            }
            if (auto value = match_value("--mcp-server")) {
                cli.mcp = true;
                cli.mcp_servers.emplace_back(*value);
                continue;
            }
            if (arg == "--mcp") {
                cli.mcp = true;
                continue;
            }
            if (arg == "--read-only") {
                cli.read_only = true;
            } else if (arg == "--agents") {
                cli.agents = true;
            } else if (arg == "--real-paths") {
                cli.real_paths = true;
            } else if (arg == "--show-tools") {
                cli.show_tools = true;
            } else if (arg == "--no-tools") {
                cli.no_tools = true;
            } else if (arg == "--transcript") {
                cli.loop.transcript = true;
            } else if (arg == "--yes") {
                cli.yes = true;
            } else if (arg == "--print-prompt") {
                cli.print_prompt = true;
            } else if (arg == "--any" || arg == "--global") {
                cli.any = true;
            } else if (arg != "--here") { // --here is the default
                cli.forward.push_back(arg);
            }
        }
        // Focal paths published earlier in the chain (`keys::focus`) keep those
        // files uncompressed and pin their tool results during compaction.
        if (auto const prior = v.prior.get(keys::focus)) {
            cli.loop.focus = signals::parse_focus(*prior);
        }
        return cli;
    }

    // The `.tools` selection for this loop, shared by the text catalog and the
    // native tool definitions so the two transports advertise the same tools.
    std::vector<std::string>
    catalog_args_for(loop_cli const& cli, std::string_view audience, agents::agent const* agent = nullptr) {
        std::vector<std::string> args{"--for", std::string(audience)};
        std::vector<std::string> exclude;
        if (cli.read_only) {
            exclude = {"edit", "write", "cli", "run"};
        }
        if (!cli.tools.empty()) {
            args.emplace_back("--only");
            args.push_back(cli.tools);
        } else if (agent != nullptr) {
            // A restricted agent advertises only what it can see. Skip the
            // filter when the agent sees everything, so the argument stays small.
            auto const        visible = agents::visible_tool_names(*agent);
            std::size_t const total   = get_all_prompts().size() + get_dynamic_prompts().size();
            if (visible.size() < total) {
                std::string joined;
                for (std::size_t i = 0; i < visible.size(); ++i) {
                    if (i != 0) {
                        joined += ',';
                    }
                    joined += visible[i];
                }
                args.emplace_back("--only");
                args.push_back(std::move(joined));
            }
        } else if (!exclude.empty()) {
            std::string joined;
            for (std::size_t i = 0; i < exclude.size(); ++i) {
                if (i != 0) {
                    joined += ',';
                }
                joined += exclude[i];
            }
            args.emplace_back("--exclude");
            args.push_back(std::move(joined));
        }
        return args;
    }

    // The native `tools` array for the request body, built from the registry.
    std::vector<nlohmann::json>
    build_native_tools(view const& v, loop_cli const& cli, agents::agent const* agent = nullptr) {
        std::vector<std::string> const args    = catalog_args_for(cli, "native", agent);
        auto const                     catalog = run_sub_prompt(v, "tools", args);
        nlohmann::json                 parsed  = nlohmann::json::parse(catalog.out, nullptr, false);
        if (parsed.is_discarded() || !parsed.is_array()) {
            throw soft_error{"ai.loop: could not build the native tool catalog\n"};
        }
        std::vector<nlohmann::json> tools;
        tools.reserve(parsed.size());
        for (auto& tool : parsed) {
            tools.push_back(std::move(tool));
        }
        return tools;
    }

    // Whether the catalog built for this loop includes a file-editing tool.
    // `--read-only` removes them; `--tools` is a comma-separated allow-list.
    bool loop_can_edit(loop_cli const& cli, agents::agent const* agent = nullptr) {
        if (agent != nullptr && (!agent->visible("edit") || !agent->visible("write"))) {
            return false;
        }
        if (cli.read_only) {
            return false;
        }
        if (cli.tools.empty()) {
            return true;
        }
        std::string_view list = cli.tools;
        while (!list.empty()) {
            auto const comma = list.find(',');
            auto       name  = list.substr(0, comma);
            while (!name.empty() && name.front() == ' ') {
                name.remove_prefix(1);
            }
            while (!name.empty() && name.back() == ' ') {
                name.remove_suffix(1);
            }
            if (name == "edit" || name == "write") {
                return true;
            }
            if (comma == std::string_view::npos) {
                break;
            }
            list.remove_prefix(comma + 1);
        }
        return false;
    }

    // The text tool catalog: the `--for chat` preamble and JSON tool list. Built
    // once per run and fingerprinted so a resumed session only receives an
    // update when it actually changed.
    std::string build_chat_catalog(view const& v, loop_cli const& cli, agents::agent const* agent = nullptr) {
        std::vector<std::string> const args    = catalog_args_for(cli, "chat", agent);
        auto const                     catalog = run_sub_prompt(v, "tools", args);
        return catalog.out;
    }

    // A deterministic FNV-1a fingerprint (std::hash is not stable across builds).
    std::string catalog_fingerprint(std::string_view catalog) {
        std::uint64_t hash = 1'469'598'103'934'665'603ULL;
        for (char const byte : catalog) {
            hash ^= static_cast<unsigned char>(byte);
            hash *= 1'099'511'628'211ULL;
        }
        return std::format("{:016x}", hash);
    }

    std::string build_agent_message(
      view const&          v,
      loop_cli const&      cli,
      alias::table const&  aliases,
      bool                 native,
      std::string const&   catalog,
      bool                 include_setup,
      bool                 include_catalog,
      agents::agent const* agent = nullptr) {
        std::string out;
        if (include_setup) {
            out += "# Agent\n\n";
            if (agent != nullptr) {
                agents::agent_context context(v, agent->info());
                context.set_native(native);
                context.set_has_edit_tools(loop_can_edit(cli, agent));
                context.set_aliases(&aliases);
                out += agent->instructions(context);
                out += "\n";
            }

            out += alias::workspace_header(v.env.working_dir, v.env.git_root, aliases);
            out += "\nRules:\n";
            out += "- Read a file before you change it; use `read`, `grep` and `glob` to find things.\n";
            out += "- Use `edit` for a targeted change and `write` to create or replace a whole file.\n";
            out += "- `read` numbers every line. To change a few lines, call `edit` with `line`/`end`\n";
            out += "  and `new` (plus optional `expect`) instead of repeating the old text.\n";
            out += "- Use `cli` to run commands (build, tests, git).\n";
            if (native) {
                out += "- Batch independent calls in one response; split them only when one depends on another.\n";
            } else {
                out += "- Batch independent calls into one answer; split them only when one depends on another.\n";
                out += "- Put several calls in one block as a `calls` array; a later item may omit `tool`\n";
                out += "  and `path`/`file` to reuse the previous call's.\n";
            }
            out += "- Never guess a file's contents.\n";
            if (!aliases.empty()) {
                out += "- The working directory is shown as a placeholder path (for example\n";
                out += "  `/prompt-ws-…`). It is not a real directory: the tools below translate it to\n";
                out += "  the real workspace. Pass paths exactly as shown to `read`/`grep`/`glob`/`edit`.\n";
            }
            out += "- Use ONLY the tools provided. Do not use any built-in code interpreter, Python\n";
            out += "  sandbox, browser, or file tool: they run elsewhere and cannot see this\n";
            out += "  workspace, so they will always report that the files do not exist. If a tool\n";
            out += "  result surprises you, call `glob` or `read` instead of giving up.\n";
            out += "- Do not produce a report, PDF, Word document, canvas, or summary instead of\n";
            out += "  doing the work. When the task says to edit, make the edit with `edit` (or\n";
            out += "  `write`) and then say what changed.\n";
            out += "- To run a build, test, or git command, use the `cli` tool; it runs in this\n";
            out += "  workspace. Never claim a tool is unavailable before trying it.\n";
            out += "- The files quoted in the task are a snapshot for reference. The authoritative\n";
            out += "  files are on disk: always `read` a file before you `edit` it. A `--line`\n";
            out += "  edit without `expect` (or `old`) is refused unless the file was read just\n";
            out += "  before it; pass `expect`/`old` for a self-validating edit, or read again.\n";
            if (v.prior.get(keys::clang_tidy)) {
                out += "- This is a clang-tidy session: the `clang-tidy` tool re-runs the checks on the\n";
                out += "  files you name, and edited files are re-checked automatically after each\n";
                out += "  edit (only what changed is reported). Use the `nolint` tool to suppress a\n";
                out += "  check on a line instead of hand-editing the line.\n";
            }

            if (cli.agents && !v.env.git_root.empty()) {
                auto const agents = run_sub_prompt(v, "agents", {});
                text::append_block(out, agents.out);
            }
        } // include_setup

        // The native transport advertises the tools structurally, so it never
        // pastes the text catalog. A resumed text session gets the catalog only
        // when its fingerprint changed.
        if (!native && include_catalog) {
            if (!include_setup) {
                out += "## Tools (updated)\n\n";
            }
            text::append_block(out, catalog);
        }

        out += "\n# Task\n\n";
        out += v.text;
        out += "\n\n";
        // Say what this session can actually do. A prompt such as `.clang-tidy`
        // must not guess whether editing tools were granted; the sink knows the
        // catalog it built above.
        if (loop_can_edit(cli, agent)) {
            out += "This session HAS the edit, write and cli tools. Apply the requested\n";
            out += "changes directly to the files named in the task; do not answer with only\n";
            out += "an explanation, a patch, or a report.\n";
        } else {
            out += "This session has NO editing tools. Explain the issues and provide patches\n";
            out += "instead of trying to edit files.\n";
        }
        if (!native) {
            out += "To act, reply with a fenced ```json tool call using ONLY the tools listed\n";
            out += "above. Do not use a built-in interpreter or sandbox.\n";
        }
        return aliases.hide(out);
    }

    // The size:mtime stamp that says whether a file changed since it was read.
    // Empty for a path that is not a readable regular file.
    std::string file_stamp(std::string const& path) {
        std::error_code ec;
        auto const      size = std::filesystem::file_size(path, ec);
        if (ec) {
            return {};
        }
        auto const mtime = std::filesystem::last_write_time(path, ec);
        if (ec) {
            return {};
        }
        return std::to_string(size) + ":" + std::to_string(mtime.time_since_epoch().count());
    }

    // A stable key for a path, so `./x.cpp` and `x.cpp` name the same read record.
    std::string path_key(std::string const& path) {
        std::error_code ec;
        auto const      canonical = std::filesystem::weakly_canonical(path, ec);
        return ec ? path : canonical.string();
    }

    // The string values of an operand/flag in a tool input, accepting the scalar
    // and array shapes `schema::parse` accepts for a variadic operand.
    std::vector<std::string> input_strings(nlohmann::json const& input, std::string_view key) {
        std::vector<std::string> values;
        auto const               it = input.find(std::string(key));
        if (it == input.end()) {
            return values;
        }
        if (it->is_string()) {
            values.push_back(it->get<std::string>());
        } else if (it->is_array()) {
            for (auto const& item : *it) {
                if (item.is_string()) {
                    values.push_back(item.get<std::string>());
                }
            }
        }
        return values;
    }

    // Whether a path looks like something clang-tidy can process.
    bool is_cpp_source(std::string_view path) {
        auto const dot = path.rfind('.');
        if (dot == std::string_view::npos) {
            return false;
        }
        std::string_view const            ext     = path.substr(dot);
        static constexpr std::string_view kExts[] = {
          ".cpp",
          ".cc",
          ".cxx",
          ".c++",
          ".hpp",
          ".hh",
          ".hxx",
          ".h++",
          ".h",
          ".ipp",
          ".tpp",
        };
        for (std::string_view const candidate : kExts) {
            if (ext == candidate) {
                return true;
            }
        }
        return false;
    }

    // The C/C++ files an edit/write/nolint batch touched, in call order.
    std::vector<std::string> edited_source_files(tool_exec::outcome const& outcome) {
        std::vector<std::string> files;
        for (auto const& call : outcome.calls) {
            if (call.name != "edit" && call.name != "write" && call.name != "nolint") {
                continue;
            }
            std::string path;
            for (char const* key : {"path", "file"}) {
                auto const it = call.input.find(key);
                if (it != call.input.end() && it->is_string()) {
                    path = it->get<std::string>();
                    break;
                }
            }
            if (!path.empty() && is_cpp_source(path) && std::ranges::find(files, path) == files.end()) {
                files.push_back(path);
            }
        }
        return files;
    }

    // Re-run clang-tidy on the just-edited files and return only what changed since
    // `baseline`, which is updated in place. clang-tidy runs as an ordinary
    // sub-prompt, so the build-dir detection and filtering match `.clang-tidy`.
    std::string clang_tidy_recheck(view const&                           v,
                                   std::vector<std::string> const&       files,
                                   std::vector<diagnostics::diagnostic>& baseline) {
        text::string_views const args(files);
        std::string              output;
        try {
            output = run_sub_prompt(v, "clang-tidy", args, std::nullopt, nullptr, false).out;
        } catch (std::exception const& failure) {
            return "### Tool: clang-tidy (recheck)\nclang-tidy could not run: " + std::string(failure.what()) + "\n";
        }
        // A missing binary or a file absent from the compilation database prints an
        // error and no diagnostics; without this guard that would read as "all fixed".
        if (output.find("command not found") != std::string::npos ||
            output.find("Error while processing") != std::string::npos)
        {
            return {};
        }

        auto const parsed = diagnostics::parse(output);
        auto const now    = diagnostics::filter_to_targets(parsed.diagnostics, files);
        auto const before = diagnostics::filter_to_targets(baseline, files);
        auto const change = diagnostics::diff(before, now);

        std::erase_if(baseline, [&](diagnostics::diagnostic const& d) {
            return diagnostics::matches_targets(d.path, files);
        });
        baseline.insert(baseline.end(), now.begin(), now.end());

        return "### Tool: clang-tidy (recheck)\n" + diagnostics::format_change(change);
    }

    // ---- loop display ---------------------------------------------------------

    constexpr std::string_view kDim   = "\x1b[2m";
    constexpr std::string_view kReset = "\x1b[0m";

    bool stderr_wants_color(bool no_color) {
        // NOLINTNEXTLINE(concurrency-mt-unsafe): read once per run, no threads.
        return !no_color && std::getenv("NO_COLOR") == nullptr && ::isatty(STDERR_FILENO) != 0;
    }

    std::string dimmed(std::string_view text, bool color) {
        if (!color) {
            return std::string(text);
        }
        std::string out(kDim);
        out += text;
        out += kReset;
        return out;
    }

    std::string_view trim_left_view(std::string_view text) {
        std::size_t index = 0;
        while (index < text.size() && (text.at(index) == ' ' || text.at(index) == '\t')) {
            ++index;
        }
        return text.substr(index);
    }

    // A Markdown code fence (``` or ~~~), possibly indented.
    bool is_fence(std::string_view line) {
        std::string_view const trimmed = trim_left_view(line);
        if (trimmed.size() < 3) {
            return false;
        }
        char const marker = trimmed.front();
        if (marker != '`' && marker != '~') {
            return false;
        }
        return trimmed.substr(0, 3) == std::string(3, marker);
    }

    // The model's prose, with the blocks that carry tool calls removed. A bare
    // JSON document (the whole answer is one call) has no prose.
    std::string prose_of(std::string_view answer) {
        auto const calls = tool_call::extract(answer);
        if (calls.empty()) {
            return std::string(answer);
        }
        std::string out;
        std::size_t pos = 0;
        while (pos < answer.size()) {
            auto const             newline  = answer.find('\n', pos);
            auto const             line_end = newline == std::string_view::npos ? answer.size() : newline;
            std::string_view const line     = answer.substr(pos, line_end - pos);
            if (!is_fence(line)) {
                out.append(line);
                out += '\n';
                pos  = newline == std::string_view::npos ? answer.size() : newline + 1;
                continue;
            }
            char const        marker      = trim_left_view(line).front();
            std::size_t       cursor      = newline == std::string_view::npos ? answer.size() : newline + 1;
            std::size_t const body_start  = cursor;
            std::size_t       close_start = answer.size();
            std::size_t       close_end   = answer.size();
            while (cursor < answer.size()) {
                auto const             inner_end  = answer.find('\n', cursor);
                auto const             inner_stop = inner_end == std::string_view::npos ? answer.size() : inner_end;
                std::string_view const inner      = answer.substr(cursor, inner_stop - cursor);
                if (is_fence(inner) && trim_left_view(inner).front() == marker) {
                    close_start = cursor;
                    close_end   = inner_end == std::string_view::npos ? answer.size() : inner_end + 1;
                    break;
                }
                cursor = inner_end == std::string_view::npos ? answer.size() : inner_end + 1;
            }
            std::string_view const body = answer.substr(body_start, close_start - body_start);
            if (tool_call::extract(body).empty()) {
                out.append(answer.substr(pos, close_end - pos));
            }
            pos = close_end;
        }
        // A bare JSON document or inline DSML markup is the call itself. A fenced
        // block starts with a backtick, so this only drops an answer that *is* the
        // protocol, not prose that happens to mention JSON.
        std::string_view const trimmed = trim_left_view(answer);
        if (!trimmed.empty() && (trimmed.front() == '{' || trimmed.front() == '[' || trimmed.front() == '<')) {
            return {};
        }
        // Inline markup has no fence to strip, so erase the call text itself.
        for (auto const& call : calls) {
            if (call.block.empty()) {
                continue;
            }
            for (std::size_t at = out.find(call.block); at != std::string::npos; at = out.find(call.block, at)) {
                out.erase(at, call.block.size());
            }
        }
        return out;
    }

    void write_prose(view const& v, result& r, std::string_view prose, bool no_color, bool raw) {
        if (text::strip_newlines(prose).empty()) {
            return;
        }
        ai::render_options options;
        options.color         = !no_color;
        options.raw           = raw;
        options.show_thinking = false;
        ai::renderer view(
          options,
          [&v, &r](std::string_view chunk) {
              write_stdout(v, r, chunk);
          },
          [&v, &r](std::string_view chunk) {
              write_stderr(v, r, chunk);
          });
        view.handle(ai::text(prose));
        view.finish();
    }

    std::size_t line_count(std::string_view text) {
        std::size_t count = 1;
        for (char const byte : text) {
            if (byte == '\n') {
                ++count;
            }
        }
        return count;
    }

    void write_tool_results(
      view const&               v,
      result&                   r,
      tool_exec::outcome const& outcome,
      std::size_t               preview_lines,
      bool                      full,
      bool                      color) {
        for (auto const& call : outcome.results) {
            std::string header = "  ⚙ " + tool_call::describe(call.name, call.input);
            if (!call.ok) {
                header += " (failed, exit " + std::to_string(call.exit_code) + ")";
            }
            header += '\n';
            write_stderr(v, r, dimmed(header, color));

            std::string_view body = call.output;
            while (!body.empty() && (body.back() == '\n' || body.back() == '\r')) {
                body.remove_suffix(1);
            }
            if (body.empty()) {
                continue;
            }
            std::size_t const total    = line_count(body);
            std::size_t const shown    = full ? total : std::min(total, preview_lines);
            std::size_t       position = 0;
            for (std::size_t index = 0; index < shown && position < body.size(); ++index) {
                auto const        newline = body.find('\n', position);
                auto const        end     = newline == std::string_view::npos ? body.size() : newline;
                std::string const line    = "    " + std::string(body.substr(position, end - position)) + "\n";
                write_stderr(v, r, dimmed(line, color));
                position = newline == std::string_view::npos ? body.size() : newline + 1;
            }
            if (shown < total) {
                std::string const note =
                  "    … " + std::to_string(total - shown) + " more lines (--show-tools for the full result)\n";
                write_stderr(v, r, dimmed(note, color));
            }
        }
    }

    void execute_ai_loop(view const& v, result& r) {
        loop_cli const cli = parse_loop_args(v);

        auto agent = agents::create_agent(cli.agent);
        if (agent == nullptr) {
            throw usage_error{"ai.loop: unknown agent '" + cli.agent + "'\n"};
        }
        agents::agent const* const agent_ptr = agent.get();

        std::string provider = cli.provider;
        if (provider.empty()) {
            if (auto const prior = v.prior.get(keys::ai_provider); prior && *prior != "debate") {
                if (auto const canonical = canonical_provider(*prior)) {
                    provider = *canonical;
                }
            }
        }
        if (provider.empty()) {
            if (auto const last = last_ai_provider(cli.any); last && *last != "debate") {
                if (auto const canonical = canonical_provider(*last)) {
                    provider = *canonical;
                }
            }
        }
        if (provider.empty()) {
            throw usage_error{"ai.loop: no provider given and no chat found; name one, e.g. `.ai.loop gap`\n"};
        }

        alias::table const aliases = cli.real_paths ? alias::table{} : alias::for_environment(v.env);

        auto setup = ai::prepare_sink(provider, cli.forward);
        if (setup.options.list) {
            r.out = ai::list_models_text(*setup.instance, setup.options);
            return;
        }
        if (setup.options.print_session) {
            r.out = ai::session_report_text(*setup.instance, setup.options);
            return;
        }
        // Connect to MCP servers before the catalog is built, so their tools are
        // advertised alongside the native ones and dispatched by the same
        // executor/policy.
        if (cli.mcp) {
            mcp::connect_report report;
            std::string         error;
            if (!mcp::connect_servers(v.env.git_root, cli.mcp_servers, report, error)) {
                throw soft_error{"ai.loop: " + error + "\n"};
            }
        }
        // API providers that accept OpenAI-style tools use the native transport;
        // browser providers keep the text protocol.
        bool const        native      = setup.instance->info().native_tools;
        std::string const catalog     = native ? std::string{} : build_chat_catalog(v, cli, agent_ptr);
        std::string const fingerprint = catalog_fingerprint(catalog);
        // The full message is what a fresh session receives (and what
        // --print-prompt shows). A resumed session gets only the task, plus the
        // catalog again when its fingerprint changed.
        std::string const full_initial =
          build_agent_message(v, cli, aliases, native, catalog, true, !native, agent_ptr);
        if (cli.print_prompt) {
            r.out = full_initial;
            r.err = aliases.describe();
            return;
        }
        if (native) {
            setup.tools = build_native_tools(v, cli, agent_ptr);
        }
        // Freeze the advertised catalog for this turn. Chat builds the same
        // selection in native form so the snapshot has names and schemas without
        // parsing the prose catalog. A tool that changes or disappears mid-turn
        // then fails as `unavailable` instead of running against a stale schema.
        catalog_snapshot snapshot;
        {
            std::vector<nlohmann::json> const defs = native ? setup.tools : build_native_tools(v, cli, agent_ptr);
            snapshot.entries.reserve(defs.size());
            for (auto const& tool : defs) {
                auto const& fn = tool.at("function");
                snapshot.entries.push_back({
                  .name        = fn.at("name").get<std::string>(),
                  .fingerprint = fn.at("parameters").dump(),
                });
            }
        }
        refuse_if_no_changes(v);
        if (text::strip_newlines(v.text).empty()) {
            throw soft_error{"ai.loop: no chain context to send\n"};
        }
        setup.options.context_tokens      = cli.loop.context_tokens;
        setup.options.reserved_completion = cli.loop.reserved_completion;
        setup.options.focus               = cli.loop.focus;
        auto       session                = ai::open_sink_session(std::move(setup));
        bool const color                  = stderr_wants_color(session.options.no_color);

        // Send the text catalog once per browser-chat session. A resumed session
        // already has it in history; only a changed catalog is sent again, and
        // then as a compact update rather than the whole preamble.
        bool const        resumed         = !session.chat->history().empty();
        bool const        catalog_changed = session.chat->catalog_fingerprint() != fingerprint;
        std::string const initial =
          resumed ? build_agent_message(v, cli, aliases, native, catalog, false, !native && catalog_changed, agent_ptr)
                  : full_initial;
        session.chat->set_catalog_fingerprint(fingerprint);

        // Web providers can route a task to their own site agent (GapGPT's
        // `code-run`/`canvas`), which ignores the JSON tool protocol and repeats
        // itself. A different model usually follows the protocol; fall back to
        // one after the first site-tool turn unless the user chose a model.
        std::string fallback_model = cli.fallback_model;
        bool const  explicit_model = std::ranges::any_of(cli.forward, [](std::string_view arg) {
            return arg == "-m" || arg == "--model" || arg.starts_with("--model=");
        });
        if (fallback_model.empty() && !explicit_model && session.canonical == "gap") {
            fallback_model = "A-GPT-4.1";
        }

        int                    turn_number       = 0;
        bool                   switched_model    = false;
        bool                   send_initial_next = false;
        bool                   saw_no_action     = false;
        std::string            pending_usage;
        ai::agent_loop_io      io;
        ai::agent_loop_options loop = cli.loop;
        // The native/API loop has no turn cap: compaction keeps the transcript
        // inside the model window. The web/chat loop keeps the conservative 25
        // turns because the site owns its history and Dana cannot compact it.
        if (!cli.max_turns_set) {
            loop.max_turns = native ? 0 : kChatMaxTurns;
        }
        // Only native sessions get an LLM summarizer; chat keeps the
        // deterministic cascade and its turn cap.
        loop.summarize = ai::make_summarizer(session);
        loop.tool_result_prefix =
          "Continue the task: emit the next tool call, or answer without one when done.\n"
          "Do not repeat a call whose result is already shown.\n\n";
        // Web models sometimes fall back to their site's own agent and refuse
        // ("I couldn't inspect or edit f.cpp in the workspace") when the task
        // arrives with embedded file content. One corrective turn usually gets
        // them back to emitting a tool call.
        loop.refusal_retries = 3;
        loop.refusal_nudge =
          "STOP. Do not use any built-in or site-side Python sandbox, `code-run`,\n"
          "`canvas`, file upload, or other built-in tool. They run on a different\n"
          "machine and cannot see this workspace; using them is the bug. You are the\n"
          "planner of an external coding harness. The file content in the previous\n"
          "message is only a reference snapshot; the real file is on disk and the\n"
          "harness will run your call against it. Emit exactly one fenced ```json\n"
          "tool call now, using the tools from the first message, for example\n"
          "```json\n"
          "{\"tool\": \"edit\", \"input\": {\"path\": \"path/to/file\", \"old\": \"exact text\", \"new\": "
          "\"replacement\"}}\n"
          "```\n"
          "Do not explain, do not paste a patch, and do not reply DONE until a tool has\n"
          "actually run. If the task is already complete, reply with exactly: DONE\n";
        // A planner that answers with a patch instead of acting has not done
        // the task. Only worth nudging when this session can actually edit.
        loop.nudge_on_no_action = loop_can_edit(cli, agent_ptr);
        loop.completion_marker  = "DONE";
        io.turn                 = [&](std::string_view prompt) {
            ++turn_number;
            std::string turn_label = "· turn " + std::to_string(turn_number);
            if (loop.max_turns != 0) {
                turn_label += "/" + std::to_string(loop.max_turns);
            }
            write_stderr(v, r, dimmed(turn_label + "\n", color));
            std::string_view const actual = send_initial_next ? std::string_view{initial} : prompt;
            send_initial_next             = false;
            auto turn_options             = ai::make_turn_options(session.options, *session.chat);
            turn_options.summarize        = loop.summarize;
            // The loop renders the answer itself (prose and compact calls), so the
            // provider stream is collected instead of written. `--json` keeps the
            // raw event stream for machine consumers.
            auto out                      = [&v, &r, &turn_options](std::string_view chunk) {
                if (turn_options.json) {
                    write_stdout(v, r, chunk);
                }
            };
            auto err = [&v, &r, &pending_usage](std::string_view chunk) {
                // The renderer reports usage at the end of the turn, before the
                // answer is rendered and before the tool results run. Hold it so
                // it lands after the turn's output instead of on top of it.
                if (chunk.find("[usage]") != std::string_view::npos) {
                    pending_usage.append(chunk);
                    return;
                }
                write_stderr(v, r, chunk);
            };
            auto result = ai::run_turn(*session.chat, *session.instance, actual, turn_options, out, err);

            if (!turn_options.json) {
                write_prose(v,
                            r,
                            prose_of(aliases.reveal(result.answer)),
                            session.options.no_color,
                            session.options.raw);
            }

            bool const no_action = !result.used_site_tools && tool_call::extract(result.answer).empty();
            if (!switched_model && !fallback_model.empty() &&
                (result.used_site_tools || (saw_no_action && no_action && loop.nudge_on_no_action)))
            {
                switched_model = true;
                std::vector<std::string> args;
                for (std::size_t j = 0; j < cli.forward.size(); ++j) {
                    std::string_view const arg = cli.forward[j];
                    if (arg == "-m" || arg == "--model") {
                        ++j;
                        continue;
                    }
                    if (arg.starts_with("--model=")) {
                        continue;
                    }
                    args.emplace_back(arg);
                }
                args.emplace_back("-m");
                args.push_back(fallback_model);
                text::string_views const fallback_args(args);
                try {
                    auto fallback     = ai::open_sink_session(ai::prepare_sink(provider, fallback_args));
                    session           = std::move(fallback);
                    send_initial_next = true;
                    write_stderr(
                      v,
                      r,
                      dimmed("! the model did not use the tools; retrying with " + fallback_model + "\n", color));
                } catch (std::exception const& failure) {
                    write_stderr(
                      v,
                      r,
                      dimmed("! could not switch to " + fallback_model + ": " + failure.what() + "\n", color));
                }
            }
            saw_no_action = no_action;
            return result;
        };
        // Durability: persist after each turn so a killed process resumes from
        // the last completed assistant message (and repairs an interrupted turn).
        io.after_turn = [&session] {
            ai::save_sink_state(session);
        };
        std::unordered_set<std::size_t> seen_results;
        int                             repeated_results       = 0;
        int                             consecutive_repeats    = 0;
        constexpr int                   kMaxConsecutiveRepeats = 8;
        bool                            last_edit_failed       = false;
        // A clang-tidy session (set by `.clang-tidy`) gets its edited files re-checked
        // automatically; `tidy_baseline` holds the diagnostics reported so far so each
        // re-check can send back only what changed.
        bool const                           tidy_active       = v.prior.get(keys::clang_tidy).has_value();
        std::vector<diagnostics::diagnostic> tidy_baseline;
        if (auto const blob = v.prior.get(keys::clang_tidy_baseline)) {
            tidy_baseline = diagnostics::parse(*blob).diagnostics;
        }
        // The version of every file the session has read, so a line edit can be
        // refused when the model never read the file or the file changed since.
        std::unordered_map<std::string, std::string> read_versions;
        io.tools_failed = [&last_edit_failed] {
            return last_edit_failed;
        };

        // One batch through the shared executor. Returns nullopt when there was
        // nothing to run; `blocks` is the model-facing text for the text
        // transport, `extra` the verify/tidy output not tied to a single call.
        struct batch_result {
            std::vector<tool_exec::outcome::call_result> results;
            std::string                                  blocks;
            std::string                                  extra;
        };

        auto execute_batch =
          [&v,
           &r,
           &cli,
           &aliases,
           &seen_results,
           &repeated_results,
           &consecutive_repeats,
           kMaxConsecutiveRepeats,
           &last_edit_failed,
           &pending_usage,
           &tidy_baseline,
           &read_versions,
           &snapshot,
           tidy_active,
           agent_ptr,
           color](std::vector<tool_call::call> calls, std::size_t found) -> std::optional<batch_result> {
            tool_exec::options exec_options;
            exec_options.yes       = cli.yes;
            exec_options.max_calls = cli.loop.max_calls_per_turn;
            exec_options.snapshot  = &snapshot;
            if (agent_ptr != nullptr) {
                exec_options.authorize = [agent_ptr](tool_call::call const& call, std::string& reason) {
                    if (!agent_ptr->authorize(call)) {
                        reason = "tool '" + call.name + "' is not allowed by agent '" +
                                 std::string(agent_ptr->info().name) + "'\n";
                        return false;
                    }
                    return true;
                };
            }
            // Refuse a blind line edit: `--line` without `--expect`/`--old` edits
            // whatever now sits at that line, which is how a model that never read
            // the file (or read a stale copy) corrupts it. A self-validating edit
            // (`--old`, or `--line` + `--expect`) is allowed, since a stale
            // snapshot then fails loudly instead of editing the wrong lines.
            exec_options.guard = [&read_versions](tool_call::call const& call, std::string& reason) {
                if (call.name != "edit" || !call.input.contains("line") || call.input.contains("expect") ||
                    call.input.contains("old") || call.input.contains("old-file"))
                {
                    return true;
                }
                auto const paths = input_strings(call.input, "path");
                if (paths.empty()) {
                    return true; // let the parser report the missing operand
                }
                std::string const& path = paths.front();
                std::string const  key  = path_key(path);
                auto const         it   = read_versions.find(key);
                if (it == read_versions.end()) {
                    reason = "edit: read " + path +
                             " before a line edit, or pass `expect`/`old` so a stale line fails loudly\n";
                    return false;
                }
                if (it->second != file_stamp(key)) {
                    reason = "edit: " + path + " changed since it was read; read it again, or pass `expect`/`old`\n";
                    return false;
                }
                return true;
            };
            if (calls.empty()) {
                write_stderr(v, r, pending_usage);
                pending_usage.clear();
                return std::nullopt;
            }
            // A web model can get stuck re-emitting a call whose result it has
            // already seen. Feeding the same block back repeats our own text
            // and burns turns, so skip it and tell the model plainly to move on.
            // The key is built before running, so a repeated batch is not executed
            // again. Key on the calls, not on the rendered blocks: the compact
            // result omits the input, so two different edits can render identically.
            // A read's key includes the file's current size/mtime, so re-reading a
            // file that changed since the last read is not mistaken for a repeat.
            std::string       key;
            std::size_t const limit = cli.loop.max_calls_per_turn;
            std::size_t const count = limit != 0 && calls.size() > limit ? limit : calls.size();
            for (std::size_t index = 0; index < count; ++index) {
                auto const& call  = calls[index];
                key              += call.name;
                key              += '\0';
                key              += call.input.dump();
                key              += '\0';
                if (call.name == "read") {
                    for (auto const& path : input_strings(call.input, "file")) {
                        key += path_key(path);
                        key += '=';
                        key += file_stamp(path_key(path));
                        key += '\0';
                    }
                }
            }
            auto const key_hash = std::hash<std::string>{}(key);
            auto const inserted = seen_results.insert(key_hash);
            if (!inserted.second) {
                ++repeated_results;
                ++consecutive_repeats;
                // A model stuck in a repeat loop must not run forever now that
                // the native loop has no turn cap. Stop and keep the last answer.
                if (consecutive_repeats >= kMaxConsecutiveRepeats) {
                    write_stderr(v, r, pending_usage);
                    pending_usage.clear();
                    write_stderr(v, r, dimmed("! stopping: the model repeated the same call too many times\n", color));
                    return std::nullopt;
                }
                if (!cli.no_tools) {
                    write_stderr(v, r, dimmed("  ! repeat call skipped\n", color));
                }
                std::string note  = "### Tool: repeat (skipped ";
                note             += std::to_string(repeated_results);
                note             += ")\nThis exact call already ran; its result is above. Do not call it again. ";
                note             += "Make a different call or answer without a tool block.\n";
                write_stderr(v, r, pending_usage);
                pending_usage.clear();
                return batch_result{{}, aliases.hide(note), {}};
            }
            consecutive_repeats = 0;
            auto const outcome  = tool_exec::run_calls(v, std::move(calls), exec_options);
            if (outcome.calls.empty()) {
                seen_results.erase(key_hash);
                write_stderr(v, r, pending_usage);
                pending_usage.clear();
                return std::nullopt;
            }
            // A batch that failed entirely is retryable: forget it, so the model
            // can resend a corrected call or retry a transient failure.
            if (outcome.failed_calls.size() == outcome.calls.size()) {
                seen_results.erase(key_hash);
            }
            // Remember the version of every file this batch read or wrote, so the
            // next line edit can tell a fresh view from a stale one. A successful
            // `write` counts: the model authored the whole file.
            for (auto const& result : outcome.results) {
                if ((result.name != "read" && result.name != "write") || !result.ok) {
                    continue;
                }
                for (auto const& path : input_strings(result.input, "file")) {
                    if (auto const stamp = file_stamp(path_key(path)); !stamp.empty()) {
                        read_versions[path_key(path)] = stamp;
                    }
                }
            }
            // A failed edit/write/read means the task is not done, so a later
            // "DONE" must not end the loop; let the agent loop nudge instead.
            last_edit_failed   = std::ranges::any_of(outcome.failed_calls, [](std::string const& name) {
                return name == "edit" || name == "write" || name == "read";
            });
            std::string blocks = aliases.hide(outcome.blocks);
            std::string extra;
            if (!cli.no_tools) {
                if (found > outcome.calls.size()) {
                    write_stderr(
                      v,
                      r,
                      dimmed("  ! dropped " + std::to_string(found - outcome.calls.size()) +
                               " call(s); the per-turn limit is " + std::to_string(cli.loop.max_calls_per_turn) + "\n",
                             color));
                }
                write_tool_results(v, r, outcome, cli.tool_preview, cli.show_tools, color);
            }
            // Optionally re-check the tree after an edit batch and feed the result
            // back in the same turn, so the model does not spend a separate turn
            // discovering that the change broke something.
            bool const edited = std::ranges::any_of(outcome.calls, [](tool_call::call const& call) {
                return call.name == "edit" || call.name == "write" || call.name == "nolint";
            });
            if (edited && !cli.verify_command.empty()) {
                try {
                    std::vector<std::string> verify_args{cli.verify_command};
                    text::string_views const verify_views(verify_args);
                    auto const  checked       = run_sub_prompt(v, "cli", verify_views, std::nullopt, nullptr, false);
                    std::string verify_block  = "### Tool: verify\n";
                    verify_block             += aliases.hide(checked.out);
                    if (!verify_block.ends_with('\n')) {
                        verify_block += '\n';
                    }
                    blocks += verify_block;
                    extra  += verify_block;
                    if (!cli.no_tools) {
                        write_stderr(v, r, dimmed("  ⚙ verify " + cli.verify_command + "\n", color));
                    }
                } catch (std::exception const& failure) {
                    write_stderr(v, r, dimmed("  ! verify failed: " + std::string(failure.what()) + "\n", color));
                }
            }
            // In a clang-tidy session, re-check the edited C/C++ files automatically and
            // feed back only what changed, so the model does not spend a turn asking for
            // a full re-run (or trust a diagnostic the edit already removed).
            if (edited && tidy_active) {
                auto const files = edited_source_files(outcome);
                if (!files.empty()) {
                    std::string change = clang_tidy_recheck(v, files, tidy_baseline);
                    if (!change.empty()) {
                        std::string const hidden  = aliases.hide(change);
                        blocks                   += hidden;
                        extra                    += hidden;
                        if (!cli.no_tools) {
                            write_stderr(
                              v,
                              r,
                              dimmed("  ⚙ clang-tidy recheck (" + std::to_string(files.size()) + " file(s))\n", color));
                        }
                    }
                }
            }
            write_stderr(v, r, pending_usage);
            pending_usage.clear();
            batch_result batch;
            batch.results = outcome.results;
            batch.blocks  = std::move(blocks);
            batch.extra   = std::move(extra);
            return batch;
        };
        io.run_tools = [&aliases, &execute_batch](std::string_view answer) -> std::optional<std::string> {
            std::string const revealed = aliases.reveal(answer);
            auto              calls    = tool_call::extract(revealed);
            std::size_t const found    = calls.size();
            auto              batch    = execute_batch(std::move(calls), found);
            if (!batch) {
                return std::nullopt;
            }
            return std::move(batch->blocks);
        };
        io.run_native_tools = [&aliases, &session, &execute_batch](
                                std::vector<ai::native_call> const& calls) -> std::optional<std::string> {
            std::vector<tool_call::call>    batch;
            std::unordered_set<std::string> answered;
            batch.reserve(calls.size());
            for (std::size_t index = 0; index < calls.size(); ++index) {
                auto const& call = calls[index];
                // A resumed transcript may already answer this id (a call issued
                // before the previous process died). Never execute it twice, but
                // still answer the current assistant message below so the
                // transcript stays valid.
                if (session.chat->is_answered(call.id)) {
                    answered.insert(call.id);
                    continue;
                }
                // The model sees the placeholder workspace; translate any path back
                // before the executor resolves it.
                nlohmann::json    input = call.arguments;
                std::string const raw   = input.dump();
                if (auto const revealed = aliases.reveal(raw); revealed != raw) {
                    input = nlohmann::json::parse(revealed, nullptr, false);
                    if (input.is_discarded() || !input.is_object()) {
                        input = call.arguments;
                    }
                }
                tool_call::call converted;
                converted.name   = call.name;
                converted.input  = std::move(input);
                converted.id     = call.id;
                converted.source = tool_call::call_source::native;
                batch.push_back(std::move(converted));
            }
            auto const skip_note = std::string{"call already answered earlier; not re-executed"};
            if (batch.empty()) {
                // Every emitted call was already answered: answer the current
                // assistant message without re-running anything.
                std::vector<ai::tool_result_message> messages;
                messages.reserve(calls.size());
                for (auto const& call : calls) {
                    messages.push_back({call.id, skip_note});
                }
                session.chat->append_tool_results(messages);
                ai::save_sink_state(session);
                return std::string{};
            }
            auto batch_out = execute_batch(std::move(batch), calls.size());
            if (!batch_out) {
                return std::nullopt;
            }
            // Answer every call id in emission order so the next assistant turn
            // is valid. A repeated or dropped batch has no per-call results, so
            // the note goes to each.
            std::vector<ai::tool_result_message> messages;
            messages.reserve(calls.size());
            std::size_t slot = 0;
            for (auto const& call : calls) {
                if (answered.contains(call.id)) {
                    messages.push_back({call.id, skip_note});
                    continue;
                }
                std::string content;
                if (slot < batch_out->results.size()) {
                    content = aliases.hide(batch_out->results[slot].output);
                } else if (batch_out->results.empty()) {
                    content = batch_out->blocks;
                } else {
                    content = "call skipped (per-turn limit)";
                }
                messages.push_back({call.id, std::move(content)});
                ++slot;
            }
            if (!batch_out->extra.empty() && !messages.empty()) {
                messages.back().content += '\n';
                messages.back().content += batch_out->extra;
            }
            session.chat->append_tool_results(messages);
            // Persist the completed batch so a later resume sees these ids as
            // answered and never re-executes them.
            ai::save_sink_state(session);
            return std::move(batch_out->blocks);
        };
        io.status = [&v, &r, color](std::string_view text) {
            write_stderr(v, r, dimmed(text, color));
        };

        auto const result = ai::run_agent_loop(initial, loop, io);

        if (result.status != 0) {
            throw prompt_error{result.status, "ai.loop: " + result.error + "\n", r.out, r.no_clipboard, v.in.piped()};
        }
        if (result.exhausted) {
            write_stderr(
              v,
              r,
              dimmed(
                "! stopped after " + std::to_string(result.turns) + " turns while the model was still calling tools\n",
                color));
        }

        ai::save_sink_state(session);
        r.out = aliases.reveal(cli.loop.transcript ? result.transcript : result.answer);
        r.published.set(keys::ai_provider, provider);
        if (!aliases.empty()) {
            r.published.set(keys::path_alias, alias::encode(aliases));
        }
        if (!r.out.empty()) {
            r.published.set(keys::ai_answer, r.out);
        }
    }

    void render_help_ai_loop(std::ostream& out) {
        out << "Usage: prompt <other prompts...> .ai.loop [PROVIDER] [LOOP-OPTIONS] [SINK-OPTIONS] [PROVIDER-OPTIONS]\n"
            << "       prompt .ai.<provider>.loop [LOOP-OPTIONS] [SINK-OPTIONS] [PROVIDER-OPTIONS]\n"
            << "\n"
            << "Run an agentic tool loop: send the task to the AI, run the tool calls in its\n"
            << "answer, feed the results back, and repeat until it answers without a call.\n"
            << "\n"
            << "  prompt .note \"add a --dry-run flag to the save prompt\" .chat.gap.loop\n"
            << "\n"
            << "The first message carries the agent preamble, the `.tools --for chat` catalog\n"
            << "(read, grep, glob, files, edit, write, cli, run), the project's AGENTS.md\n"
            << "(`--agents`) and the chain context. Absolute paths are replaced with a stable\n"
            << "placeholder workspace (`/prompt-ws-…`) and translated back on every tool call;\n"
            << "`--real-paths` sends the real ones. Read-only tools and edits inside the\n"
            << "workspace run without asking; anything else goes through the policy\n"
            << "(`--yes` allows asks but never a deny). Each later turn carries only the\n"
            << "`### Tool:` results, so the conversation stays coherent. The final answer\n"
            << "becomes the chain context and the clipboard; the streamed turns are\n"
            << "display-only. The chat is saved, so a later `.ai.reply` continues it.\n"
            << "\n"
            << "The provider is the one baked into the alias (`.chat.gap.loop`, `.ai.gap.loop`\n"
            << "for the API), else a leading PROVIDER or --provider, else the AI sink earlier\n"
            << "in the chain, else the chat this terminal used last. `--any` reads the\n"
            << "globally newest chat.\n"
            << "\n";
        render_sink_help(out);
        out << "\n"
            << "Loop options:\n"
            << "  --max-turns N            Assistant turns (default 25 chat, unlimited AI; 0 = unlimited)\n"
            << "  --max-calls N            Tool calls per turn (default 64; 0 = unlimited)\n"
            << "  --tool-head N            Lines kept per tool result (default 400)\n"
            << "  --tool-bytes N           Bytes kept per tool result (default 65536)\n"
            << "  --context-tokens N       Model context window used for compaction (0 = default)\n"
            << "  --reserve-tokens N       Completion tokens reserved from the window (default 4096)\n"
            << "  --mcp                    Connect the configured MCP servers and advertise their tools\n"
            << "  --mcp-server NAME        Connect only the named MCP server (repeatable)\n"
            << "  --tools NAME[,NAME...]   Only these tools in the catalog\n"
            << "  --agent NAME             Agent controller: build (default), plan\n"
            << "  --read-only              Drop edit/write/cli/run from the catalog\n"
            << "  --agents                 Embed the project's AGENTS.md and friends\n"
            << "  --real-paths             Send real absolute paths, not a placeholder workspace\n"
            << "  --show-tools             Show the full tool result, not a preview\n"
            << "  --no-tools               Do not show tool results at all\n"
            << "  --tool-preview N         Lines of each tool result to show (default 12)\n"
            << "  --verify CMD             After an edit/write batch, run CMD and feed its output\n"
            << "                           back in the same turn (e.g. a build or clang-tidy)\n"
            << "  --transcript             Final context is the whole loop, not the last answer\n"
            << "  --yes                    Turn policy asks into allows (never a deny)\n"
            << "  --print-prompt           Print the assembled first message and exit\n"
            << "  --provider NAME          Use this provider\n"
            << "  --fallback-model NAME    Switch to NAME if the model uses its site tools\n"
            << "                           or refuses to act (GapGPT defaults to A-GPT-4.1\n"
            << "                           when no -m is given)\n"
            << "  --any, --global          Infer the provider from the globally newest chat\n"
            << "  --here                   Infer it from this terminal (the default)\n"
            << "\n"
            << "Notes:\n"
            << "  - Native API loops have no turn cap: the transcript is compacted, and older\n"
            << "    turns are summarized, to fit the model window. Web/chat loops stop at 25\n"
            << "    turns unless --max-turns says otherwise.\n"
            << "  - Read-only tools run freely; edit/write/cli/run go through the policy\n"
            << "    (~/.config/prompt/policy, <git-root>/.prompt/policy), which asks by default.\n"
            << "  - A failed tool call is fed back as `Status: failed`, so the model can retry.\n"
            << "  - Every provider option (`-m`, `-s`, `-c`, `--new`, `--timeout`, …) is forwarded.\n"
            << "\n"
            << "Examples:\n"
            << "  prompt .note \"fix the failing test\" .chat.gap.loop\n"
            << "  prompt .note \"review app/prompt/main.cpp\" .chat.dseek.loop --read-only\n"
            << "  prompt .note \"...\" .ai.loop gap --max-turns 10 --yes\n"
            << "  prompt .note \"...\" .ai.gap.loop --print-prompt\n";
    }

    void complete_ai_loop(dana::completion_request const& request, std::ostream& out) {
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
        dana::completion::write_items(out, request.prefix, kProviders);
    }

    void execute_ai_argv(
      view const&        v,
      result&            r,
      std::string_view   provider,
      text::string_views args,
      std::string_view   context) {
        // A `.paths.hide` earlier in the chain published the mapping: hide what the
        // model reads, reveal what the user gets back. `--print-prompt` must show
        // exactly what would be sent, so it keeps the hidden form.
        alias::table aliases;
        if (auto const fact = v.prior.get(keys::path_alias)) {
            if (auto decoded = alias::decode(*fact)) {
                aliases = std::move(*decoded);
            }
        }
        bool const        inspect        = inspect_only(args);
        std::string const hidden_context = inspect ? std::string(context) : aliases.hide(context);

        if (!inspect) {
            refuse_if_no_changes(v);
            if (text::strip_newlines(hidden_context).empty()) {
                throw soft_error{std::string(v.name) + ": no chain context to send\n"};
            }
        }

        if (native_ai_provider(provider)) {
            execute_ai_native(v, r, provider, args, hidden_context);
            if (!inspect && !aliases.empty()) {
                r.out = aliases.reveal(r.out);
                if (!r.out.empty()) {
                    r.published.set(keys::ai_answer, r.out);
                }
            }
            return;
        }
        std::string const tool_name = "ai." + std::string(provider);
        auto const        tool      = fs::bin_tool(tool_name, v.env.exe_path, v.env.git_root);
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

        auto const result = run_sink_tool(v, r, std::move(argv), hidden_context, std::chrono::milliseconds{0});

        if (chainable) {
            // The styled stream already reached the terminal; the chain context and
            // the clipboard take the plain answer instead. An empty answer still
            // replaces the (styled) stream, so no frames leak onward.
            if (auto plain = answer.take()) {
                r.out = std::move(*plain);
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
            throw prompt_error{code, std::move(message), r.out, r.no_clipboard, v.in.piped()};
        }

        if (chainable) {
            // Facts for a later `.ai.reply` in the same chain: which provider just
            // answered, and the answer it already holds. The answer is revealed so
            // it matches the (revealed) chain context `.ai.reply` compares against.
            if (!aliases.empty()) {
                r.out = aliases.reveal(r.out);
            }
            r.published.set(keys::ai_provider, provider);
            if (!r.out.empty()) {
                r.published.set(keys::ai_answer, r.out);
            }
        }
    }

    void execute_ai(view const& v, result& r, std::string_view provider) {
        execute_ai_argv(v, r, provider, v.args, v.text);
    }

    // `.ai.reply`: continue the chat this terminal talked to last (or the one the
    // previous AI sink in this chain started), sending only the newly appended
    // text. Provider options are forwarded unchanged; `-c` and `--reply` are ours.
    void execute_ai_reply(view const& v, result& r) {
        std::string const             prefix = "ai.reply: ";
        std::string                   provider;
        bool                          global = false;
        std::vector<std::string_view> forward;

        for (std::size_t i = 0; i < v.args.size(); ++i) {
            std::string_view const arg = v.args[i];
            if (arg == "--provider") {
                if (i + 1 >= v.args.size()) {
                    throw usage_error{prefix + "--provider needs a name\n"};
                }
                provider = std::string(v.args[++i]);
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

        if (provider.empty()) {
            if (auto const prior = v.prior.get(keys::ai_provider)) {
                if (*prior == "debate") {
                    throw usage_error{prefix + "the last AI here was a debate; name a provider, e.g. .ai.reply grok\n"};
                }
                if (auto const canonical = canonical_provider(*prior)) {
                    provider = *canonical;
                }
            }
        }
        if (provider.empty()) {
            if (auto const last = last_ai_provider(global)) {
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
        std::string_view context = v.text;
        if (auto const previous = v.prior.get(keys::ai_answer)) {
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
        execute_ai_argv(v, r, provider, args, context);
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

    void execute_ai_chatgpt(view const& v, result& r) {
        execute_ai(v, r, kChatgpt.name);
    }

    void execute_ai_claude(view const& v, result& r) {
        execute_ai(v, r, kClaude.name);
    }

    void execute_ai_dseek(view const& v, result& r) {
        execute_ai(v, r, kDseek.name);
    }

    void execute_ai_gap(view const& v, result& r) {
        execute_ai(v, r, kGap.name);
    }

    void execute_ai_gemini(view const& v, result& r) {
        execute_ai(v, r, kGemini.name);
    }

    void execute_ai_grok(view const& v, result& r) {
        execute_ai(v, r, kGrok.name);
    }

    void execute_ai_kimi(view const& v, result& r) {
        execute_ai(v, r, kKimi.name);
    }

    void execute_ai_perplexity(view const& v, result& r) {
        execute_ai(v, r, kPerplexity.name);
    }

    void execute_ai_avalai(view const& v, result& r) {
        execute_ai(v, r, kAvalai.name);
    }

    void execute_ai_chatgpt_api(view const& v, result& r) {
        execute_ai(v, r, kChatgptApi.name);
    }

    void execute_ai_claude_api(view const& v, result& r) {
        execute_ai(v, r, kClaudeApi.name);
    }

    void execute_ai_dseek_api(view const& v, result& r) {
        execute_ai(v, r, kDseekApi.name);
    }

    void execute_ai_gap_api(view const& v, result& r) {
        execute_ai(v, r, kGapApi.name);
    }

    void execute_ai_gemini_api(view const& v, result& r) {
        execute_ai(v, r, kGeminiApi.name);
    }

    void execute_ai_grok_api(view const& v, result& r) {
        execute_ai(v, r, kGrokApi.name);
    }

    void execute_ai_kimi_api(view const& v, result& r) {
        execute_ai(v, r, kKimiApi.name);
    }

    void execute_ai_perplexity_api(view const& v, result& r) {
        execute_ai(v, r, kPerplexityApi.name);
    }

    void execute_ai_avalai_api(view const& v, result& r) {
        execute_ai(v, r, kAvalaiApi.name);
    }

    void execute_ai_lms(view const& v, result& r) {
        execute_ai(v, r, kLms.name);
    }

    void execute_ai_openai(view const& v, result& r) {
        execute_ai(v, r, kOpenai.name);
    }

    void execute_ai_openrouter(view const& v, result& r) {
        execute_ai(v, r, kOpenrouter.name);
    }

    void execute_ai_debate(view const& v, result& r) {
        execute_ai(v, r, kDebate.name);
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

namespace {

    DANA_PROMPT({
      .name           = "chat.chatgpt",
      .summary        = "Send the accumulated chain context to ChatGPT and use its answer as the next context.",
      .execute_fn     = &execute_ai_chatgpt,
      .render_help_fn = &render_help_ai_chatgpt,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_chatgpt,
    });

    DANA_PROMPT({
      .name           = "chat.claude",
      .summary        = "Send the accumulated chain context to Claude and use its answer as the next context.",
      .execute_fn     = &execute_ai_claude,
      .render_help_fn = &render_help_ai_claude,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_claude,
    });

    DANA_PROMPT({
      .name           = "chat.dseek",
      .summary        = "Send the accumulated chain context to DeepSeek and use its answer as the next context.",
      .execute_fn     = &execute_ai_dseek,
      .render_help_fn = &render_help_ai_dseek,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_dseek,
    });

    DANA_PROMPT({
      .name           = "chat.gap",
      .summary        = "Send the accumulated chain context to GapGPT and use its answer as the next context.",
      .execute_fn     = &execute_ai_gap,
      .render_help_fn = &render_help_ai_gap,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_gap,
    });

    DANA_PROMPT({
      .name           = "chat.gemini",
      .summary        = "Send the accumulated chain context to Gemini and use its answer as the next context.",
      .execute_fn     = &execute_ai_gemini,
      .render_help_fn = &render_help_ai_gemini,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_gemini,
    });

    DANA_PROMPT({
      .name           = "chat.grok",
      .summary        = "Send the accumulated chain context to Grok and use its answer as the next context.",
      .execute_fn     = &execute_ai_grok,
      .render_help_fn = &render_help_ai_grok,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_grok,
    });

    DANA_PROMPT({
      .name           = "chat.kimi",
      .summary        = "Send the accumulated chain context to Kimi and use its answer as the next context.",
      .execute_fn     = &execute_ai_kimi,
      .render_help_fn = &render_help_ai_kimi,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_kimi,
    });

    DANA_PROMPT({
      .name           = "chat.perplexity",
      .summary        = "Send the accumulated chain context to Perplexity and use its answer as the next context.",
      .execute_fn     = &execute_ai_perplexity,
      .render_help_fn = &render_help_ai_perplexity,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_perplexity,
    });

    DANA_PROMPT({
      .name           = "chat.avalai",
      .summary        = "Send the accumulated chain context to AvalAI Chat and use its answer as the next context.",
      .execute_fn     = &execute_ai_avalai,
      .render_help_fn = &render_help_ai_avalai,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_avalai,
    });

    DANA_PROMPT({
      .name = "ai.chatgpt",
      .summary =
        "Send the accumulated chain context to the OpenAI API (ChatGPT) and use its answer as the next context.",
      .execute_fn     = &execute_ai_chatgpt_api,
      .render_help_fn = &render_help_ai_chatgpt_api,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_chatgpt_api,
    });

    DANA_PROMPT({
      .name           = "ai.claude",
      .summary        = "Send the accumulated chain context to the Claude API and use its answer as the next context.",
      .execute_fn     = &execute_ai_claude_api,
      .render_help_fn = &render_help_ai_claude_api,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_claude_api,
    });

    DANA_PROMPT({
      .name       = "ai.dseek",
      .summary    = "Send the accumulated chain context to the DeepSeek API and use its answer as the next context.",
      .execute_fn = &execute_ai_dseek_api,
      .render_help_fn = &render_help_ai_dseek_api,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_dseek_api,
    });

    DANA_PROMPT({
      .name           = "ai.gap",
      .summary        = "Send the accumulated chain context to the GapGPT API and use its answer as the next context.",
      .execute_fn     = &execute_ai_gap_api,
      .render_help_fn = &render_help_ai_gap_api,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_gap_api,
    });

    DANA_PROMPT({
      .name           = "ai.gemini",
      .summary        = "Send the accumulated chain context to the Gemini API and use its answer as the next context.",
      .execute_fn     = &execute_ai_gemini_api,
      .render_help_fn = &render_help_ai_gemini_api,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_gemini_api,
    });

    DANA_PROMPT({
      .name       = "ai.grok",
      .summary    = "Send the accumulated chain context to the xAI API (Grok) and use its answer as the next context.",
      .execute_fn = &execute_ai_grok_api,
      .render_help_fn = &render_help_ai_grok_api,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_grok_api,
    });

    DANA_PROMPT({
      .name = "ai.kimi",
      .summary =
        "Send the accumulated chain context to the Moonshot API (Kimi) and use its answer as the next context.",
      .execute_fn     = &execute_ai_kimi_api,
      .render_help_fn = &render_help_ai_kimi_api,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_kimi_api,
    });

    DANA_PROMPT({
      .name       = "ai.perplexity",
      .summary    = "Send the accumulated chain context to the Perplexity API and use its answer as the next context.",
      .execute_fn = &execute_ai_perplexity_api,
      .render_help_fn = &render_help_ai_perplexity_api,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_perplexity_api,
    });

    DANA_PROMPT({
      .name           = "ai.avalai",
      .summary        = "Send the accumulated chain context to the AvalAI API and use its answer as the next context.",
      .execute_fn     = &execute_ai_avalai_api,
      .render_help_fn = &render_help_ai_avalai_api,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_avalai_api,
    });

    DANA_PROMPT({
      .name = "ai.lms",
      .summary =
        "Send the accumulated chain context to a local LM Studio model and use its answer as the next context.",
      .execute_fn     = &execute_ai_lms,
      .render_help_fn = &render_help_ai_lms,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_lms,
    });

    DANA_PROMPT({
      .name    = "ai.openai",
      .summary = "Send the accumulated chain context to the OpenAI API (or any OpenAI-compatible endpoint) and use its "
                 "answer as "
                 "the next context.",
      .execute_fn     = &execute_ai_openai,
      .render_help_fn = &render_help_ai_openai,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_openai,
    });

    DANA_PROMPT({
      .name           = "ai.openrouter",
      .summary        = "Send the accumulated chain context to OpenRouter and use its answer as the next context.",
      .execute_fn     = &execute_ai_openrouter,
      .render_help_fn = &render_help_ai_openrouter,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_openrouter,
    });

    DANA_PROMPT({
      .name    = "ai.debate",
      .summary = "Ask two or more AIs the same question and let them verify each other's answers, round after round.",
      .execute_fn     = &execute_ai_debate,
      .render_help_fn = &render_help_ai_debate,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_debate,
    });

    DANA_PROMPT({
      .name           = "ai.reply",
      .summary        = "Reply in the last AI chat from this terminal and use its answer as the next context.",
      .execute_fn     = &execute_ai_reply,
      .render_help_fn = &render_help_ai_reply,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_reply,
    });

    DANA_PROMPT({
      .name           = "chat.reply",
      .summary        = "Reply in the last browser-chat from this terminal and use its answer as the next context.",
      .execute_fn     = &execute_ai_reply,
      .render_help_fn = &render_help_ai_reply,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_reply,
    });

    DANA_PROMPT({
      .name           = "chat.debate",
      .summary        = "Ask two or more browser-chat AIs the same question and let them verify each other's answers.",
      .execute_fn     = &execute_ai_debate,
      .render_help_fn = &render_help_ai_debate,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_debate,
    });

    // The agentic loop: `.ai.loop` plus one alias per provider, so the provider is
    // part of the prompt name and the model sees the same tools either way.
    DANA_PROMPT({
      .name           = "ai.loop",
      .summary        = "Let the AI read and edit files and run commands, turn after turn, until the task is done.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "chat.loop",
      .summary        = "Let a browser-chat AI read and edit files and run commands, turn after turn, until done.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "chat.chatgpt.loop",
      .summary        = "Agentic tool loop on ChatGPT: it reads and edits files and runs commands until done.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "chat.claude.loop",
      .summary        = "Agentic tool loop on Claude: it reads and edits files and runs commands until done.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "chat.dseek.loop",
      .summary        = "Agentic tool loop on DeepSeek: it reads and edits files and runs commands until done.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "chat.gap.loop",
      .summary        = "Agentic tool loop on GapGPT: it reads and edits files and runs commands until done.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "chat.gemini.loop",
      .summary        = "Agentic tool loop on Gemini: it reads and edits files and runs commands until done.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "chat.grok.loop",
      .summary        = "Agentic tool loop on Grok: it reads and edits files and runs commands until done.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "chat.kimi.loop",
      .summary        = "Agentic tool loop on Kimi: it reads and edits files and runs commands until done.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "chat.perplexity.loop",
      .summary        = "Agentic tool loop on Perplexity: it reads and edits files and runs commands until done.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "chat.avalai.loop",
      .summary        = "Agentic tool loop on AvalAI Chat: it reads and edits files and runs commands until done.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "ai.chatgpt.loop",
      .summary        = "Agentic tool loop on the OpenAI API (ChatGPT): it reads and edits files and runs commands.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "ai.claude.loop",
      .summary        = "Agentic tool loop on the Claude API: it reads and edits files and runs commands.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "ai.dseek.loop",
      .summary        = "Agentic tool loop on the DeepSeek API: it reads and edits files and runs commands.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "ai.gap.loop",
      .summary        = "Agentic tool loop on the GapGPT API: it reads and edits files and runs commands.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "ai.gemini.loop",
      .summary        = "Agentic tool loop on the Gemini API: it reads and edits files and runs commands.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "ai.grok.loop",
      .summary        = "Agentic tool loop on the xAI API (Grok): it reads and edits files and runs commands.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "ai.kimi.loop",
      .summary        = "Agentic tool loop on the Moonshot API (Kimi): it reads and edits files and runs commands.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "ai.perplexity.loop",
      .summary        = "Agentic tool loop on the Perplexity API: it reads and edits files and runs commands.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "ai.avalai.loop",
      .summary        = "Agentic tool loop on the AvalAI API: it reads and edits files and runs commands.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "ai.lms.loop",
      .summary        = "Agentic tool loop on a local LM Studio model: it reads and edits files and runs commands.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "ai.openai.loop",
      .summary        = "Agentic tool loop on the OpenAI API: it reads and edits files and runs commands until done.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

    DANA_PROMPT({
      .name           = "ai.openrouter.loop",
      .summary        = "Agentic tool loop on OpenRouter: it reads and edits files and runs commands until done.",
      .execute_fn     = &execute_ai_loop,
      .render_help_fn = &render_help_ai_loop,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_loop,
    });

} // namespace
