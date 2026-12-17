#pragma once

// The shared command line behind `ai.lms`, `ai.openai`, `ai.openrouter` (and,
// as the web providers land, the rest of the family): read the prompt, open the
// conversation, stream one turn or a REPL, and persist the chat for -c/--reply.

#include "../core/strings.hpp"
#include "providers/provider.hpp"
#include "render.hpp"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace dana::ai {

    struct [[nodiscard]] cli_options {
        std::vector<std::string>    prompt;
        std::vector<std::string>    files;
        std::optional<bool>         prompt_file;
        std::optional<std::int64_t> prompt_limit;
        std::string                 model;
        std::string                 system;
        // Ordered system parts. The agent path fills this so a native request
        // carries the agent prompt as a real system message; empty for a plain
        // sink, which keeps using `system`.
        std::vector<std::string> system_parts;
        bool                     interactive = false;
        bool                     continue_   = false;
        bool                     new_        = false;
        std::optional<bool>      thinking;
        bool                     json     = false;
        bool                     raw      = false;
        bool                     tty      = false;
        bool                     copy     = false;
        bool                     no_color = false;
        bool                     debug    = false;
        long                     timeout  = 600; // todo: use chrono
        std::string              base_url;
        std::string              api_key;
        std::vector<std::string> params;
        std::vector<std::string> browser;
        std::string              profile;
        std::string              family;
        bool                     open_only     = false;
        bool                     exact         = false;
        bool                     print_session = false;
        bool                     print_prompt  = false;
        bool                     stdin_only    = false;
        std::string              context_file;
        // Model context window in tokens (0 = provider default). Phase 7 uses it
        // to compact the transcript before a request approaches the limit.
        std::size_t context_tokens      = 0;
        // Completion tokens reserved out of the context window.
        std::size_t reserved_completion = 4096;
        // Focal paths from `keys::focus`, passed to compaction/compress.
        std::vector<std::string> focus;
        bool                     reply = false;
        std::string              terminal_scope;
        int                      width  = 0;
        int                      height = 0;
        bool                     list   = false;
        bool                     all    = false;
    };

    // Parse one provider's arguments (the same flags every `ai.*` command takes).
    cli_options parse_cli_options(provider const& instance, text::string_views argv);

    // `ai.<provider>`: the whole command.
    int run_provider_cli(std::string_view provider_name, text::string_views argv);

    // `ai.keys`: where each API provider's key would come from.
    int run_keys_cli(text::string_views argv);

    // `ai.debate`: the relay (implemented once the web providers land).
    int run_debate_cli(text::string_views argv);

    // One turn, shared by the CLI and the `.ai.*` sinks.  `out`/`err` receive the
    // display bytes; the plain answer is returned in `answer`.
    struct [[nodiscard]] turn_options {
        bool                        json     = false;
        bool                        raw      = false;
        bool                        tty      = false;
        bool                        no_color = false;
        bool                        debug    = false;
        std::optional<bool>         thinking;
        std::optional<bool>         prompt_file;
        std::optional<std::int64_t> prompt_limit;
        std::vector<std::string>    files;
        std::string                 context_file;
        int                         width  = 0;
        int                         height = 0;
        // Optional LLM summarizer for compaction (see compaction::options).
        std::function<std::string(std::string_view)> summarize;
        // Optional observer for the normalized stream events (thinking, text,
        // tool calls, …). Called before rendering; it never replaces out/err.
        std::function<void(stream_event const&)> on_event;
        // Optional cancellation predicate polled while a request streams. When
        // it returns true the HTTP transfer aborts promptly.
        std::function<bool()> cancel;
        // Extra fields merged into every --json event (the debate tags provider/round).
        nlohmann::json json_fields = nlohmann::json::object();
    };

    // Token accounting reported by a provider for one or more model calls.
    // Counts are zero when the provider does not report usage.
    struct [[nodiscard]] token_usage {
        std::int64_t prompt_tokens     = 0;
        std::int64_t completion_tokens = 0;
        std::int64_t total_tokens      = 0;

        [[nodiscard]] bool empty() const {
            return prompt_tokens == 0 && completion_tokens == 0 && total_tokens == 0;
        }

        void add(token_usage const& other) {
            prompt_tokens     += other.prompt_tokens;
            completion_tokens += other.completion_tokens;
            total_tokens      += other.total_tokens;
        }
    };

    // Normalize a provider usage object. Accepts both OpenAI-style names
    // (`prompt_tokens`, `completion_tokens`, `total_tokens`) and the
    // input/output aliases some endpoints use.
    [[nodiscard]] token_usage parse_token_usage(nlohmann::json const& data);

    struct [[nodiscard]] turn_result {
        int         status = 0;
        std::string answer;
        // The provider surfaced a tool its own site ran (GapGPT's Python
        // `code-run`, a canvas report, …). The agent loop uses this to nudge a
        // model that fell back to the site agent instead of emitting a call.
        bool used_site_tools = false;
        // Native Dana tool calls the model emitted. Empty in text mode; the
        // agent loop executes these through the same orchestration as text calls.
        std::vector<native_call> calls;
        // Coarse failure classification; `none` on success.
        turn_failure failure = turn_failure::none;
        // Token usage reported by the provider for this turn, when available.
        token_usage usage;
    };

    turn_result run_turn(
      conversation&           chat,
      provider const&         instance,
      std::string_view        prompt,
      turn_options const&     options,
      renderer::writer        out,
      renderer::writer const& err);

    // The text a prompt argument list denotes: joined, or stdin when empty.
    std::string read_prompt(text::string_views parts);

    // Copy `text` to the system clipboard (best effort; false when no tool exists).
    bool copy_answer(std::string_view text) noexcept;

    // The `--list` and `--print-session` reports as text, for the in-process sinks
    // (which must write into the chain's stdout buffer, not the process's).
    std::string list_models_text(provider& instance, cli_options const& options);
    std::string session_report_text(provider& instance, cli_options const& options);

} // namespace dana::ai
