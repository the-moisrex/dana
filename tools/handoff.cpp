#include "../ai/handoff.hpp"

#include "../agents/agent_flags.hpp"
#include "../agents/naming.hpp"
#include "../ai/conversation_store.hpp"
#include "../ai/providers/registry.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/completion.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/sink.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    namespace {

        struct [[nodiscard]] handoff_options {
            std::string provider;
            std::string session;
            bool        global        = false;
            std::size_t max_bytes     = ai::handoff::kDefaultMaxBytes;
            bool        max_bytes_set = false;
            std::size_t max_tokens    = 0;
        };

        std::size_t parse_count(std::string_view const flag, std::string_view const value) {
            std::size_t parsed   = 0;
            auto const [ptr, ec] = std::from_chars(value.begin(), value.end(), parsed);
            if (ec != std::errc{} || ptr != value.end()) {
                throw usage_error{std::format("handoff: {} needs a non-negative integer\n", flag)};
            }
            return parsed;
        }

        handoff_options parse_handoff_args() {
            handoff_options opts;
            auto const&     args = context.args();
            for (std::size_t i = 0; i < args.size(); ++i) {
                std::string_view const arg         = args[i];
                auto const             value_after = [&](std::string_view const flag) -> std::string_view {
                    if (i + 1 >= args.size()) {
                        throw usage_error{std::format("handoff: {} needs a value\n", flag)};
                    }
                    return args[++i];
                };
                if (arg == "--provider") {
                    opts.provider = std::string(value_after("--provider"));
                    continue;
                }
                if (arg.starts_with("--provider=")) {
                    opts.provider = std::string(arg.substr(std::string_view{"--provider="}.size()));
                    continue;
                }
                if (arg == "--session") {
                    opts.session = std::string(value_after("--session"));
                    continue;
                }
                if (arg.starts_with("--session=")) {
                    opts.session = std::string(arg.substr(std::string_view{"--session="}.size()));
                    continue;
                }
                if (arg == "--max-bytes") {
                    opts.max_bytes     = parse_count("--max-bytes", value_after("--max-bytes"));
                    opts.max_bytes_set = true;
                    continue;
                }
                if (arg.starts_with("--max-bytes=")) {
                    opts.max_bytes = parse_count("--max-bytes", arg.substr(std::string_view{"--max-bytes="}.size()));
                    opts.max_bytes_set = true;
                    continue;
                }
                if (arg == "--max-tokens") {
                    opts.max_tokens = parse_count("--max-tokens", value_after("--max-tokens"));
                    continue;
                }
                if (arg.starts_with("--max-tokens=")) {
                    opts.max_tokens = parse_count("--max-tokens", arg.substr(std::string_view{"--max-tokens="}.size()));
                    continue;
                }
                if (arg == "--any" || arg == "--global") {
                    opts.global = true;
                    continue;
                }
                if (arg == "--here") {
                    opts.global = false;
                    continue;
                }
                if (arg.starts_with('-')) {
                    throw usage_error{std::format("handoff: unknown option: {}\n", arg)};
                }
                if (!opts.provider.empty()) {
                    throw usage_error{"handoff: provide at most one provider\n"};
                }
                opts.provider = std::string(arg);
            }
            if (!opts.provider.empty() && !opts.session.empty()) {
                throw usage_error{"handoff: --provider and --session cannot be combined\n"};
            }
            if (opts.max_tokens > 0) {
                // Conservative token estimate used across the AI layer: ~3 bytes
                // per token. Keep the smaller of the two bounds when both are set.
                std::size_t const token_bytes = opts.max_tokens * 3;
                opts.max_bytes = opts.max_bytes_set ? std::min(opts.max_bytes, token_bytes) : token_bytes;
            }
            return opts;
        }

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
                    if (auto const canonical = ai::canonical_provider(qualified)) {
                        return canonical;
                    }
                }
            }
            return ai::canonical_provider(actor_view);
        }

        std::string previous_answer() {
            if (auto const prior = context.prior().get(fact_keys::ai_answer)) {
                return std::string(*prior);
            }
            chain_scope const* const scope = context.scope();
            if (scope != nullptr && !scope->reply_answer.empty()) {
                return scope->reply_answer;
            }
            return {};
        }

        node_task execute_handoff() {
            handoff_options opts = parse_handoff_args();

            std::string provider;
            if (opts.session.empty()) {
                if (!opts.provider.empty()) {
                    if (opts.provider == "debate") {
                        throw usage_error{"handoff: the source is a debate; name one provider, e.g. .handoff grok\n"};
                    }
                    auto const canonical = ai::canonical_provider(opts.provider);
                    if (!canonical) {
                        throw usage_error{"handoff: unknown provider '" + opts.provider + "'\n"};
                    }
                    provider = *canonical;
                }
                if (provider.empty()) {
                    if (auto const previous = context.prior().get(fact_keys::ai_provider)) {
                        if (*previous == "debate") {
                            throw usage_error{
                              "handoff: the last AI here was a debate; name a provider, e.g. .handoff grok\n"};
                        }
                        if (auto const canonical = ai::canonical_provider(*previous)) {
                            provider = *canonical;
                        }
                    }
                }
                if (provider.empty() && context.prior().get(fact_keys::ai_answer)) {
                    if (auto const from_actor = provider_from_reply_actor()) {
                        provider = *from_actor;
                    }
                }
                if (provider.empty()) {
                    if (auto const last = agents::last_ai_provider(opts.global)) {
                        if (*last == "debate") {
                            throw usage_error{
                              "handoff: the last AI chat here was a debate; name a provider, e.g. .handoff grok\n"};
                        }
                        if (auto const canonical = ai::canonical_provider(*last)) {
                            provider = *canonical;
                        } else {
                            throw soft_error{"handoff: unknown provider in the saved terminal state: " + *last + "\n"};
                        }
                    }
                }
                if (provider.empty()) {
                    throw soft_error{
                      "handoff: no AI chat found" + std::string{opts.global ? " yet" : " in this terminal yet"} +
                      "; start one with .ai.<provider>, or name a provider\n"};
                }
            }

            std::optional<ai::conversation_store::conversation> source;
            if (!opts.session.empty()) {
                source = ai::conversation_store::load_session(opts.session);
                if (!source) {
                    throw soft_error{"handoff: no saved session '" + opts.session + "'\n"};
                }
            } else {
                source = ai::conversation_store::load_provider(provider, opts.global);
                if (!source) {
                    if (opts.global) {
                        throw soft_error{"handoff: no saved conversation for '" + provider + "'\n"};
                    }
                    throw soft_error{"handoff: no chat in this terminal for '" + provider + "'; start one with .ai." +
                                     provider + ", or pass --any\n"};
                }
            }

            std::string const next_step = ai::handoff::trailing_instruction(context.text(), previous_answer());
            std::string const out       = ai::handoff::render(*source, next_step, opts.max_bytes);
            co_yield out;
            co_return;
        }

        constexpr std::array<std::string_view, 20> kProviders{
          "chatgpt",    "claude",         "dseek",      "gap",       "gemini",     "grok",       "kimi",
          "perplexity", "chatgpt-api",    "claude-api", "dseek-api", "gap-api",    "gemini-api", "grok-api",
          "kimi-api",   "perplexity-api", "lms",        "openai",    "openrouter", "debate",
        };

        constexpr std::array<std::string_view, 4> kByteValues{"4096", "8192", "16384", "32768"};
        constexpr std::array<std::string_view, 4> kTokenValues{"1000", "2000", "4000", "8000"};

        void complete_handoff(completion_request const& request, std::ostream& out) {
            if (completion::write_values_after_flag(out, request, "--provider", kProviders)) {
                return;
            }
            if (completion::write_values_after_flag(out, request, "--max-bytes", kByteValues)) {
                return;
            }
            if (completion::write_values_after_flag(out, request, "--max-tokens", kTokenValues)) {
                return;
            }
            for (auto const provider : kProviders) {
                if (completion::matches(request.prefix, provider)) {
                    completion::write_item(out, provider, "AI provider");
                }
            }
            for (auto const flag :
                 {"--provider", "--session", "--any", "--global", "--here", "--max-bytes", "--max-tokens"})
            {
                if (completion::matches(request.prefix, flag)) {
                    completion::write_item(out, flag, {});
                }
            }
        }

        constexpr std::string_view help_handoff = R"HELP(Usage: prompt <other prompts...> .handoff [PROVIDER] [OPTIONS]
       prompt .handoff [PROVIDER] [OPTIONS]

Turn a saved AI conversation into a bounded handoff document for a new agent.
The document lists the conversation's User/Assistant turns and a `## Next step`
section, and replaces the running chain context:

  prompt .chat.chatgpt.plan .note "build it" .handoff .ai.gap.build

The source provider is inferred: an explicit PROVIDER/--provider, else the AI
sink earlier in the same chain, else the chat this terminal talked to last.
`--any` reads the globally newest chat. The saved transcript is bounded by
whole turns: the original task and the most recent turns are kept, with an
omission marker between them.

Options:
  PROVIDER, --provider NAME  Source provider (e.g. chatgpt, claude, gap, openai)
  --session ID               Read a saved ACP/TUI session instead of a provider chat
  --any, --global            Use the globally newest provider chat
  --here                     Require this terminal (the default)
  --max-bytes N              Output size bound in bytes (default: 24576)
  --max-tokens N             Output bound in estimated tokens (~3 bytes each)
  -h, --help                 Show this help message

Notes:
  - Chained right after an AI sink, the previous answer is dropped from the
    chain text before it becomes the `## Next step` instruction.
  - This sink does not change the active provider facts, so name the target
    agent's provider explicitly (`.ai.gap.build`, not a bare `.ai.reply`).
  - A debate cannot be handed off directly; name one of its providers.
)HELP";

    } // namespace

    DANA_TOOL({
      .name           = "handoff",
      .summary        = "Turn a saved AI conversation into a bounded handoff document for a new agent.",
      .render_help_fn = help_handoff | dana::as_help,
      .step_fn        = &execute_handoff,
      .role           = chain_role::sink,
      .complete_fn    = &complete_handoff,
      .category       = dana::tool_category::ai,
    });

} // namespace dana
