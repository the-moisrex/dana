#include "../agents/agent.hpp"
#include "../agents/agent_prompt.hpp"
#include "../agents/bridge.hpp"
#include "../agents/catalog.hpp"
#include "../agents/naming.hpp"
#include "../agents/tool_runner.hpp"
#include "../agents/toolset.hpp"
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
#include <functional>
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
        if (auto const flag = prior_of(v).get(keys::no_changes); flag && !flag->empty()) {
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
        throw tool_error{1,
                         "ai." + std::string(provider) + ": the turn failed\n",
                         r.out,
                         r.no_clipboard,
                         in_of(v).piped()};
    }

    // ---- the agentic loop: `.ai.<provider>.<agent>` --------------------------

    // The size:mtime stamp that says whether a file changed since it was read.
    // Empty for a path that is not a readable regular file.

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

    using dana::text::lstrip_view;

    // A Markdown code fence (``` or ~~~), possibly indented.
    bool is_fence(std::string_view line) {
        std::string_view const trimmed = lstrip_view(line);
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
            char const        marker      = lstrip_view(line).front();
            std::size_t       cursor      = newline == std::string_view::npos ? answer.size() : newline + 1;
            std::size_t const body_start  = cursor;
            std::size_t       close_start = answer.size();
            std::size_t       close_end   = answer.size();
            while (cursor < answer.size()) {
                auto const             inner_end  = answer.find('\n', cursor);
                auto const             inner_stop = inner_end == std::string_view::npos ? answer.size() : inner_end;
                std::string_view const inner      = answer.substr(cursor, inner_stop - cursor);
                if (is_fence(inner) && lstrip_view(inner).front() == marker) {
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
        std::string_view const trimmed = lstrip_view(answer);
        if (!trimmed.empty() && (trimmed.front() == '{' || trimmed.front() == '[' || trimmed.front() == '<')) {
            return {};
        }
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
      view const&              v,
      result&                  r,
      tool_batch_result const& outcome,
      std::size_t              preview_lines,
      bool                     full,
      bool                     color) {
        for (auto const& call : outcome.results) {
            // The call's header was already printed when it started (see the
            // `tool_start` display hook), so only the outcome body is printed
            // here. A failure still needs its exit code.
            if (!call.ok) {
                write_stderr(v, r, dimmed("    (failed, exit " + std::to_string(call.exit_code) + ")\n", color));
            }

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
        agents::agent_config config;
        std::string          provider;
        std::string          agent = "build";
    };

    std::size_t parse_positive(std::string_view flag, std::string_view text) {
        std::size_t value    = 0;
        auto const [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (ec != std::errc{} || ptr != text.data() + text.size() || value == 0) {
            throw usage_error{"ai.agent: " + std::string(flag) + " needs a positive number\n"};
        }
        return value;
    }

    // Like `parse_positive`, but 0 is allowed (`--max-turns 0` = unlimited).
    std::size_t parse_non_negative(std::string_view flag, std::string_view text) {
        std::size_t value    = 0;
        auto const [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (ec != std::errc{} || ptr != text.data() + text.size()) {
            throw usage_error{"ai.agent: " + std::string(flag) + " needs a non-negative number\n"};
        }
        return value;
    }

    // Resolve a provider token in the mode the prompt name selected: `ai.gap`
    // means the API variant (`gap-api`) when one exists, while `chat.gap`
    // always means the browser-session provider.
    std::string canonical_for_mode(agents::agent_mode mode, std::string_view name) {
        // A name that already carries a mode prefix keeps it; a bare name takes
        // the prompt name's mode (`ai.gap` -> `gap-api`, `chat.gap` -> `gap`).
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

    loop_cli parse_loop_args(view const& v, agents::agent_prompt_name const& parsed) {
        loop_cli cli;
        cli.provider = parsed.provider.empty() ? std::string{} : canonical_for_mode(parsed.mode, parsed.provider);
        if (!parsed.agent.empty()) {
            cli.agent = std::string(parsed.agent);
        }

        std::size_t i = 0;
        if (cli.provider.empty() && !v.args.empty()) {
            std::string_view const first = v.args[0];
            if (!first.empty() && first.front() != '-' && canonical_provider(first)) {
                cli.provider = canonical_for_mode(parsed.mode, first);
                i            = 1;
            }
        }

        auto take_value = [&](std::string_view flag) -> std::string_view {
            if (i + 1 >= v.args.size()) {
                throw usage_error{"ai.agent: " + std::string(flag) + " needs a value\n"};
            }
            return v.args[++i];
        };

        for (; i < v.args.size(); ++i) {
            std::string_view const arg         = v.args[i];
            auto                   match_value = [&](std::string_view flag) -> std::optional<std::string_view> {
                auto const m = match_flag(arg, flag);
                if (!m.hit) {
                    return std::nullopt;
                }
                return m.value.empty() ? take_value(flag) : m.value;
            };

            if (auto value = match_value("--max-turns")) {
                cli.config.loop.max_turns = static_cast<int>(parse_non_negative("--max-turns", *value));
                cli.config.max_turns_set  = true;
                continue;
            }
            if (auto value = match_value("--max-calls")) {
                cli.config.loop.max_calls_per_turn = parse_positive("--max-calls", *value);
                continue;
            }
            if (auto value = match_value("--tool-head")) {
                cli.config.loop.tool_head_lines = parse_positive("--tool-head", *value);
                continue;
            }
            if (auto value = match_value("--tool-bytes")) {
                cli.config.loop.tool_max_bytes = parse_positive("--tool-bytes", *value);
                continue;
            }
            if (auto value = match_value("--context-tokens")) {
                cli.config.loop.context_tokens = parse_positive("--context-tokens", *value);
                continue;
            }
            if (auto value = match_value("--reserve-tokens")) {
                cli.config.loop.reserved_completion = parse_positive("--reserve-tokens", *value);
                continue;
            }
            if (auto value = match_value("--tool-preview")) {
                cli.config.tool_preview = parse_positive("--tool-preview", *value);
                continue;
            }
            if (auto value = match_value("--verify")) {
                cli.config.verify_command = std::string(*value);
                continue;
            }
            if (auto value = match_value("--tools")) {
                cli.config.tools = std::string(*value);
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
                cli.config.fallback_model = std::string(*value);
                continue;
            }
            if (auto value = match_value("--mcp-server")) {
                cli.config.mcp = true;
                cli.config.mcp_servers.emplace_back(*value);
                continue;
            }
            if (arg == "--mcp") {
                cli.config.mcp = true;
                continue;
            }
            if (arg == "--read-only") {
                cli.config.read_only = true;
            } else if (arg == "--agents") {
                cli.config.agents = true;
            } else if (arg == "--real-paths") {
                cli.config.real_paths = true;
            } else if (arg == "--show-tools") {
                cli.config.show_tools = true;
            } else if (arg == "--no-tools") {
                cli.config.no_tools = true;
            } else if (arg == "--transcript") {
                cli.config.loop.transcript = true;
            } else if (arg == "--yes") {
                cli.config.yes = true;
            } else if (arg == "--print-prompt") {
                cli.config.print_prompt = true;
            } else if (arg == "--any" || arg == "--global") {
                cli.config.any = true;
            } else if (arg != "--here") { // --here is the default
                cli.config.forward.push_back(arg);
            }
        }
        if (auto const prior = prior_of(v).get(keys::focus)) {
            cli.config.loop.focus = signals::parse_focus(*prior);
        }
        cli.config.explicit_model = std::ranges::any_of(cli.config.forward, [](std::string_view arg) {
            return arg == "-m" || arg == "--model" || arg.starts_with("--model=");
        });
        return cli;
    }

    // The semantic policy for an agent turn: routine work is allowed, `.env`
    // reads and access outside the workspace ask, and a project-scoped "always"
    // grant is a fallback that can only settle an ask (never widen a deny or
    // override an allow). User and project permission files are layered over the
    // defaults, then the agent's own rules.
    permission::policy
    build_agent_permission_policy(view const& v, bool read_only, std::span<permission::rule const> agent_rules = {}) {
        std::string                   error;
        auto const&                   env     = env_of(v);
        auto const                    project = env.working_dir.string();
        auto const                    saved   = state::permission_list(project, error);
        std::vector<permission::rule> grants;
        grants.reserve(saved.size());
        for (auto const& record : saved) {
            grants.push_back({record.action, record.resource, permission::effect::allow});
        }
        auto base = permission::default_agent_policy(read_only);

        std::string config_error;
        auto const  user_rules = permission::load_rules(permission::user_permissions_path(), config_error);
        if (!config_error.empty()) {
            std::println(stderr, "prompt: {}", config_error);
        }
        config_error.clear();
        auto const root          = env.git_root.empty() ? env.working_dir : env.git_root;
        auto const project_rules = permission::load_rules(root / ".prompt" / "permissions.json", config_error);
        if (!config_error.empty()) {
            std::println(stderr, "prompt: {}", config_error);
        }
        if (!user_rules.empty()) {
            base = permission::override_with(std::move(base), user_rules);
        }
        if (!project_rules.empty()) {
            base = permission::override_with(std::move(base), project_rules);
        }
        if (!agent_rules.empty()) {
            base = permission::override_with(std::move(base),
                                             std::vector<permission::rule>(agent_rules.begin(), agent_rules.end()));
        }
        return permission::with_saved_grants(std::move(base), grants);
    }

    void execute_ai_loop(view const& v, result& r, agents::agent_prompt_name const& parsed) {
        loop_cli cli = parse_loop_args(v, parsed);

        auto agent = agents::create_agent(cli.agent);
        if (agent == nullptr) {
            throw usage_error{"ai.agent: unknown agent '" + cli.agent + "'\n"};
        }

        std::string provider = cli.provider;
        // A providerless `.chat.<agent>` / `.ai.<agent>` should reuse a provider
        // of the same kind: the name's mode is a hint for the implicit lookup.
        auto const mode_ok   = [&](std::string_view name) {
            auto* const found = ai::find_provider(name);
            return found == nullptr || found->info().api == (parsed.mode == agents::agent_mode::ai);
        };
        if (provider.empty()) {
            if (auto const prior = prior_of(v).get(keys::ai_provider); prior && *prior != "debate") {
                if (auto const canonical = canonical_provider(*prior); canonical && mode_ok(*canonical)) {
                    provider = *canonical;
                }
            }
        }
        if (provider.empty()) {
            if (auto const last = last_ai_provider(cli.config.any); last && *last != "debate") {
                if (auto const canonical = canonical_provider(*last); canonical && mode_ok(*canonical)) {
                    provider = *canonical;
                }
            }
        }
        if (provider.empty()) {
            throw usage_error{"ai.agent: no provider given and no chat found; name one, e.g. `.ai.gap.build`\n"};
        }

        alias::table const aliases = cli.config.real_paths ? alias::table{} : alias::for_environment(env_of(v));

        std::vector<std::string> forward;
        forward.reserve(cli.config.forward.size());
        for (std::string_view const arg : cli.config.forward) {
            forward.emplace_back(arg);
        }
        text::string_views const forward_views(forward);

        auto setup       = ai::prepare_sink(provider, forward_views);
        cli.config.model = setup.options.model.empty() ? setup.instance->info().default_model : setup.options.model;
        if (setup.options.list) {
            r.out = ai::list_models_text(*setup.instance, setup.options);
            return;
        }
        if (setup.options.print_session) {
            r.out = ai::session_report_text(*setup.instance, setup.options);
            return;
        }
        if (cli.config.mcp) {
            mcp::connect_report report;
            std::string         error;
            if (!mcp::connect_servers(env_of(v).git_root, cli.config.mcp_servers, report, error)) {
                throw soft_error{"ai.agent: " + error + "\n"};
            }
        }

        bool const        native      = setup.instance->info().native_tools;
        agents::toolset   toolset     = agents::effective_toolset(agent->tools(), cli.config);
        std::string const catalog     = native ? std::string{} : agents::build_chat_catalog(v, toolset, cli.config);
        std::string const fingerprint = agents::catalog_fingerprint(catalog);
        // The instructions may differ between transports (the build agent has a
        // native and a text variant), so resolve them with the real mode set.
        agents::agent_context prompt_context(v, agent->info(), v.text);
        prompt_context.set_native(native);
        std::string const instructions = agent->instructions(prompt_context);
        std::string const full_initial =
          agents::build_agent_message(v, toolset, cli.config, aliases, native, catalog, true, !native, instructions);
        if (cli.config.print_prompt) {
            r.out = full_initial;
            r.err = aliases.describe();
            return;
        }
        if (native) {
            setup.tools = agents::build_native_tools(v, toolset, cli.config);
            // Native requests carry the agent prompt as a real system message
            // instead of folding it into the first user turn.
            if (!setup.options.system.empty()) {
                setup.options.system_parts.push_back(setup.options.system);
                setup.options.system.clear();
            }
            setup.options.system_parts.push_back(
              agents::build_agent_system(v, toolset, cli.config, aliases, native, instructions));
        }

        catalog_snapshot snapshot;
        {
            std::vector<nlohmann::json> const defs =
              native ? setup.tools : agents::build_native_tools(v, toolset, cli.config);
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
            throw soft_error{"ai.agent: no chain context to send\n"};
        }
        setup.options.context_tokens      = cli.config.loop.context_tokens;
        setup.options.reserved_completion = cli.config.loop.reserved_completion;
        setup.options.focus               = cli.config.loop.focus;
        auto       session                = ai::open_sink_session(std::move(setup));
        bool const color                  = stderr_wants_color(session.options.no_color);
        bool const json                   = session.options.json;
        bool const no_color               = session.options.no_color;
        bool const raw                    = session.options.raw;

        std::string           pending_usage;
        agents::bridge_config bridge_config;
        bridge_config.cli       = session.options;
        bridge_config.summarize = ai::make_summarizer(session);
        bridge_config.out       = [&v, &r, json](std::string_view chunk) {
            if (json) {
                write_stdout(v, r, chunk);
            }
        };
        bridge_config.err = [&v, &r, &pending_usage](std::string_view chunk) {
            if (chunk.find("[usage]") != std::string_view::npos) {
                pending_usage.append(chunk);
                return;
            }
            write_stderr(v, r, chunk);
        };
        auto transport = agents::make_bridge(std::move(session), std::move(bridge_config));

        agents::agent_context context(v, agent->info(), v.text);
        context.set_bridge(std::move(transport));
        context.set_config(cli.config);
        context.set_aliases(&aliases);
        context.set_native(native);
        context.set_has_edit_tools(toolset.can_edit());
        context.set_tools_visible(toolset);
        context.set_catalog(catalog);
        context.set_fingerprint(fingerprint);
        context.set_snapshot(&snapshot);
        {
            agents::permission_gate gate = agent->permission();
            gate.policy                  = std::make_shared<permission::policy const>(
              build_agent_permission_policy(v, cli.config.read_only || agent->read_only(), gate.rules));
            gate.ask           = &permission::tty_ask;
            gate.ask_question  = &question::tty_ask;
            auto const project = env_of(v).working_dir.string();
            gate.on_always     = [project](permission::request const& req) {
                std::string error;
                for (auto const& resource : req.save) {
                    (void) state::permission_save(project, req.action, resource, error);
                }
            };
            context.set_permission(std::move(gate));
        }

        agents::agent_display display;
        display.status = [&v, &r, color](std::string_view text) {
            write_stderr(v, r, dimmed(text, color));
        };
        display.usage = [&v, &r, &pending_usage](std::string_view) {
            if (!pending_usage.empty()) {
                write_stderr(v, r, pending_usage);
                pending_usage.clear();
            }
        };
        display.prose = [&v, &r, no_color, raw, json](std::string_view text) {
            if (!json) {
                write_prose(v, r, prose_of(text), no_color, raw);
            }
        };
        display.results = [&v, &r, &pending_usage, color, no_tools = cli.config.no_tools](
                            tool_batch_result const& outcome,
                            std::size_t              preview,
                            bool                     full) {
            if (!pending_usage.empty()) {
                write_stderr(v, r, pending_usage);
                pending_usage.clear();
            }
            if (!no_tools) {
                write_tool_results(v, r, outcome, preview, full, color);
            }
        };
        display.tool_start = [&v, &r, color, no_tools = cli.config.no_tools](tool_call::call const& call) {
            if (no_tools) {
                return;
            }
            // A normal CLI run prints the line; a chain child also forwards it to
            // the editor, which renders a structured tool entry instead of raw
            // stderr (the parent does not stream the child's stderr).
            write_stderr(v, r, dimmed("  ⚙ " + tool_call::describe(call) + "\n", color));
            ask_bridge::tool_started(call);
        };
        display.turn_start = [&v, &r, color](int number, int max_turns) {
            std::string label = "· turn " + std::to_string(number);
            if (max_turns != 0) {
                label += "/" + std::to_string(max_turns);
            }
            write_stderr(v, r, dimmed(label + "\n", color));
        };
        context.set_display(std::move(display));

        context.set_tools(std::make_unique<agents::tool_runner>(
          v,
          aliases,
          context.config(),
          context.display(),
          context.permission(),
          &snapshot));

        context.set_reopen_bridge([&v, &r, &pending_usage, provider, json, forward = cli.config.forward](
                                    std::string_view model) -> std::unique_ptr<agents::bridge> {
            std::vector<std::string> args;
            for (std::size_t index = 0; index < forward.size(); ++index) {
                std::string_view const arg = forward[index];
                if (arg == "-m" || arg == "--model") {
                    ++index;
                    continue;
                }
                if (arg.starts_with("--model=")) {
                    continue;
                }
                args.emplace_back(arg);
            }
            args.emplace_back("-m");
            args.emplace_back(model);
            text::string_views const views(args);
            try {
                auto                  fallback = ai::open_sink_session(ai::prepare_sink(provider, views));
                agents::bridge_config config;
                config.cli       = fallback.options;
                config.summarize = ai::make_summarizer(fallback);
                config.out       = [&v, &r, json](std::string_view chunk) {
                    if (json) {
                        write_stdout(v, r, chunk);
                    }
                };
                config.err = [&v, &r, &pending_usage](std::string_view chunk) {
                    if (chunk.find("[usage]") != std::string_view::npos) {
                        pending_usage.append(chunk);
                        return;
                    }
                    write_stderr(v, r, chunk);
                };
                return agents::make_bridge(std::move(fallback), std::move(config));
            } catch (std::exception const&) {
                return nullptr;
            }
        });

        agents::agent_result result;
        try {
            result = agents::sync_wait(agent->run(context));
        } catch (agents::agent_failure const& failure) {
            throw tool_error{to_exit_code(failure.status),
                             "ai.agent: " + std::string(failure.what()) + "\n",
                             r.out,
                             r.no_clipboard,
                             in_of(v).piped()};
        }
        if (result.cancelled) {
            throw tool_error{130, "ai.agent: cancelled\n", r.out, r.no_clipboard, in_of(v).piped()};
        }
        if (result.exhausted) {
            write_stderr(
              v,
              r,
              dimmed(
                "! stopped after " + std::to_string(result.turns) + " turns while the model was still calling tools\n",
                color));
        }

        context.transport().save();
        r.out = aliases.reveal(cli.config.loop.transcript ? result.transcript : result.answer);
        r.published.set(keys::ai_provider, provider);
        r.published.set(keys::agent, cli.agent);
        if (!aliases.empty()) {
            r.published.set(keys::path_alias, alias::encode(aliases));
        }
        if (!r.out.empty()) {
            r.published.set(keys::ai_answer, r.out);
        }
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
        if (auto const fact = prior_of(v).get(keys::path_alias)) {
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
        auto const        tool      = fs::bin_tool(tool_name, env_of(v).exe_path, env_of(v).git_root);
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
            throw tool_error{code, std::move(message), r.out, r.no_clipboard, in_of(v).piped()};
        }

        if (chainable) {
            // Facts for a later `.ai.reply` in the same chain: which provider just
            // answered, and the answer it already holds. The answer is revealed so
            // it matches the (revealed) chain context `.ai.reply` compares against.
            if (!aliases.empty()) {
                r.out = aliases.reveal(r.out);
            }
            r.published.set(keys::ai_provider, provider);
            r.published.set(keys::agent, "plain");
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
            if (auto const prior = prior_of(v).get(keys::ai_provider)) {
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
        if (auto const previous = prior_of(v).get(keys::ai_answer)) {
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

namespace dana {

    // The single entry point behind every generated `.ai.*` / `.chat.*` name.
    void run_agent_prompt(view const& v, result& r) {
        auto const parsed = agents::parse_agent_prompt(v.name);
        if (parsed.agent == "plain") {
            std::string provider{parsed.provider};
            auto const  mode_ok = [&](std::string_view name) {
                auto* const found = ai::find_provider(name);
                return found == nullptr || found->info().api == (parsed.mode == agents::agent_mode::ai);
            };
            if (provider.empty()) {
                if (auto const prior = prior_of(v).get(keys::ai_provider); prior && *prior != "debate") {
                    if (auto const canonical = canonical_provider(*prior); canonical && mode_ok(*canonical)) {
                        provider = *canonical;
                    }
                }
            }
            if (provider.empty()) {
                if (auto const last = last_ai_provider(false); last && *last != "debate") {
                    if (auto const canonical = canonical_provider(*last); canonical && mode_ok(*canonical)) {
                        provider = *canonical;
                    }
                }
            }
            if (provider.empty()) {
                throw usage_error{"ai.plain: no provider given and no chat found; name one, e.g. `.ai.gap`\n"};
            }
            execute_ai_argv(v, r, provider, v.args, v.text);
            return;
        }
        execute_ai_loop(v, r, parsed);
    }

} // namespace dana

namespace {

    DANA_TOOL({
      .name           = "chat.chatgpt",
      .summary        = "Send the accumulated chain context to ChatGPT and use its answer as the next context.",
      .execute_fn     = &execute_ai_chatgpt,
      .render_help_fn = &render_help_ai_chatgpt,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_chatgpt,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.claude",
      .summary        = "Send the accumulated chain context to Claude and use its answer as the next context.",
      .execute_fn     = &execute_ai_claude,
      .render_help_fn = &render_help_ai_claude,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_claude,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.dseek",
      .summary        = "Send the accumulated chain context to DeepSeek and use its answer as the next context.",
      .execute_fn     = &execute_ai_dseek,
      .render_help_fn = &render_help_ai_dseek,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_dseek,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.gap",
      .summary        = "Send the accumulated chain context to GapGPT and use its answer as the next context.",
      .execute_fn     = &execute_ai_gap,
      .render_help_fn = &render_help_ai_gap,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_gap,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.gemini",
      .summary        = "Send the accumulated chain context to Gemini and use its answer as the next context.",
      .execute_fn     = &execute_ai_gemini,
      .render_help_fn = &render_help_ai_gemini,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_gemini,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.grok",
      .summary        = "Send the accumulated chain context to Grok and use its answer as the next context.",
      .execute_fn     = &execute_ai_grok,
      .render_help_fn = &render_help_ai_grok,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_grok,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.kimi",
      .summary        = "Send the accumulated chain context to Kimi and use its answer as the next context.",
      .execute_fn     = &execute_ai_kimi,
      .render_help_fn = &render_help_ai_kimi,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_kimi,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.perplexity",
      .summary        = "Send the accumulated chain context to Perplexity and use its answer as the next context.",
      .execute_fn     = &execute_ai_perplexity,
      .render_help_fn = &render_help_ai_perplexity,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_perplexity,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.avalai",
      .summary        = "Send the accumulated chain context to AvalAI Chat and use its answer as the next context.",
      .execute_fn     = &execute_ai_avalai,
      .render_help_fn = &render_help_ai_avalai,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_avalai,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name = "ai.chatgpt",
      .summary =
        "Send the accumulated chain context to the OpenAI API (ChatGPT) and use its answer as the next context.",
      .execute_fn     = &execute_ai_chatgpt_api,
      .render_help_fn = &render_help_ai_chatgpt_api,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_chatgpt_api,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "ai.claude",
      .summary        = "Send the accumulated chain context to the Claude API and use its answer as the next context.",
      .execute_fn     = &execute_ai_claude_api,
      .render_help_fn = &render_help_ai_claude_api,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_claude_api,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name       = "ai.dseek",
      .summary    = "Send the accumulated chain context to the DeepSeek API and use its answer as the next context.",
      .execute_fn = &execute_ai_dseek_api,
      .render_help_fn = &render_help_ai_dseek_api,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_dseek_api,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "ai.gap",
      .summary        = "Send the accumulated chain context to the GapGPT API and use its answer as the next context.",
      .execute_fn     = &execute_ai_gap_api,
      .render_help_fn = &render_help_ai_gap_api,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_gap_api,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "ai.gemini",
      .summary        = "Send the accumulated chain context to the Gemini API and use its answer as the next context.",
      .execute_fn     = &execute_ai_gemini_api,
      .render_help_fn = &render_help_ai_gemini_api,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_gemini_api,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name       = "ai.grok",
      .summary    = "Send the accumulated chain context to the xAI API (Grok) and use its answer as the next context.",
      .execute_fn = &execute_ai_grok_api,
      .render_help_fn = &render_help_ai_grok_api,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_grok_api,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name = "ai.kimi",
      .summary =
        "Send the accumulated chain context to the Moonshot API (Kimi) and use its answer as the next context.",
      .execute_fn     = &execute_ai_kimi_api,
      .render_help_fn = &render_help_ai_kimi_api,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_kimi_api,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name       = "ai.perplexity",
      .summary    = "Send the accumulated chain context to the Perplexity API and use its answer as the next context.",
      .execute_fn = &execute_ai_perplexity_api,
      .render_help_fn = &render_help_ai_perplexity_api,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_perplexity_api,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "ai.avalai",
      .summary        = "Send the accumulated chain context to the AvalAI API and use its answer as the next context.",
      .execute_fn     = &execute_ai_avalai_api,
      .render_help_fn = &render_help_ai_avalai_api,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_avalai_api,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name = "ai.lms",
      .summary =
        "Send the accumulated chain context to a local LM Studio model and use its answer as the next context.",
      .execute_fn     = &execute_ai_lms,
      .render_help_fn = &render_help_ai_lms,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_lms,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name    = "ai.openai",
      .summary = "Send the accumulated chain context to the OpenAI API (or any OpenAI-compatible endpoint) and use its "
                 "answer as "
                 "the next context.",
      .execute_fn     = &execute_ai_openai,
      .render_help_fn = &render_help_ai_openai,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_openai,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "ai.openrouter",
      .summary        = "Send the accumulated chain context to OpenRouter and use its answer as the next context.",
      .execute_fn     = &execute_ai_openrouter,
      .render_help_fn = &render_help_ai_openrouter,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_openrouter,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name    = "ai.debate",
      .summary = "Ask two or more AIs the same question and let them verify each other's answers, round after round.",
      .execute_fn     = &execute_ai_debate,
      .render_help_fn = &render_help_ai_debate,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_debate,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "ai.reply",
      .summary        = "Reply in the last AI chat from this terminal and use its answer as the next context.",
      .execute_fn     = &execute_ai_reply,
      .render_help_fn = &render_help_ai_reply,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_reply,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.reply",
      .summary        = "Reply in the last browser-chat from this terminal and use its answer as the next context.",
      .execute_fn     = &execute_ai_reply,
      .render_help_fn = &render_help_ai_reply,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_reply,
      .category       = dana::tool_category::ai,
    });

    DANA_TOOL({
      .name           = "chat.debate",
      .summary        = "Ask two or more browser-chat AIs the same question and let them verify each other's answers.",
      .execute_fn     = &execute_ai_debate,
      .render_help_fn = &render_help_ai_debate,
      .role           = chain_role::sink,
      .complete_fn    = &complete_ai_debate,
      .category       = dana::tool_category::ai,
    });

} // namespace
