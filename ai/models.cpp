#include "models.hpp"

#include <algorithm>
#include <array>

namespace dana::ai::models {

    namespace {

        // ChatGPT
        constexpr std::array<std::string_view, 7> kChatgptModels{
          "auto",
          "gpt-5",
          "gpt-5-mini",
          "gpt-4o",
          "gpt-4o-mini",
          "o3",
          "o4-mini",
        };

        // Claude
        constexpr std::array<std::string_view, 4> kClaudeModels{"auto", "sonnet", "opus", "haiku"};
        constexpr std::array<alias, 8>            kClaudeAliases{
          {
           {.from = "auto", .to = ""},
           {.from = "default", .to = ""},
           {.from = "sonnet", .to = "claude-sonnet-4-5-20250929"},
           {.from = "sonnet-4-5", .to = "claude-sonnet-4-5-20250929"},
           {.from = "opus", .to = "claude-opus-4-1-20250805"},
           {.from = "opus-4-1", .to = "claude-opus-4-1-20250805"},
           {.from = "haiku", .to = "claude-haiku-4-5-20251001"},
           {.from = "haiku-4-5", .to = "claude-haiku-4-5-20251001"},
           },
        };

        // DeepSeek
        constexpr std::array<std::string_view, 2> kDeepseekModels{"deepseek_reasoner", "deepseek_chat"};

        // GapGPT. The friendly labels are accepted by `--model`; every `A-…` id is
        // accepted verbatim too. Some aliases still point at ids the site keeps
        // accepting even though they are not in the current picker list.
        constexpr std::array<std::string_view, 16> kGapModels{
          "A-GAP",
          "A-GPT-6-ASTRA",
          "A-GPT-5.5",
          "A-GPT4O",
          "A-GPT4O-MINI",
          "A-GPT-4.1",
          "A-O1",
          "A-O4-MINI",
          "A-GEMINI-3-PRO",
          "A-CLAUDE",
          "A-SONNET-4.6",
          "A-OPUS-4.5",
          "A-DEEPSEEK-PRO",
          "A-DEEPSEEK-R1",
          "A-GROK-4",
          "A-KIMI-K3",
        };
        constexpr std::array<alias, 22> kGapAliases{
          {
           {.from = "gap", .to = "A-GAP"},
           {.from = "gpt-6-astra", .to = "A-GPT-6-ASTRA"},
           {.from = "gpt6", .to = "A-GPT-6-ASTRA"},
           {.from = "gpt-4o", .to = "A-GPT4O"},
           {.from = "gpt-4o-mini", .to = "A-GPT4O-MINI"},
           {.from = "gpt-4.1", .to = "A-GPT-4.1"},
           {.from = "gpt-5", .to = "A-GPT-5"},
           {.from = "o1", .to = "A-O1"},
           {.from = "o4-mini", .to = "A-O4-MINI"},
           {.from = "gemini", .to = "A-GEMINI"},
           {.from = "gemini-pro", .to = "A-GEMINI-3-PRO"},
           {.from = "claude", .to = "A-CLAUDE"},
           {.from = "sonnet", .to = "A-SONNET"},
           {.from = "opus", .to = "A-OPUS"},
           {.from = "deepseek", .to = "A-DEEPSEEK"},
           {.from = "deepseek-r1", .to = "A-DEEPSEEK-R1"},
           {.from = "deepseek-v3", .to = "A-DEEPSEEK-V3"},
           {.from = "grok", .to = "A-GROK"},
           {.from = "grok-3", .to = "A-GROK-3"},
           {.from = "grok-4", .to = "A-GROK-4"},
           {.from = "kimi", .to = "A-KIMI"},
           {.from = "kimi3", .to = "A-KIMI-K3"},
           },
        };

        // Gemini
        constexpr std::array<std::string_view, 4> kGeminiModels{
          "auto",
          "gemini-pro",
          "gemini-flash",
          "gemini-flash-lite",
        };
        constexpr std::array<alias, 7> kGeminiAliases{
          {
           {.from = "auto", .to = "auto"},
           {.from = "default", .to = "auto"},
           {.from = "gemini", .to = "gemini-pro"},
           {.from = "pro", .to = "gemini-pro"},
           {.from = "flash", .to = "gemini-flash"},
           {.from = "lite", .to = "gemini-flash-lite"},
           {.from = "flash-lite", .to = "gemini-flash-lite"},
           },
        };

        // Grok
        constexpr std::array<std::string_view, 6> kGrokModels{
          "fast",
          "expert",
          "grok-4",
          "grok-3",
          "grok-3-mini",
          "grok-3-thinking",
        };

        // Kimi
        constexpr std::array<std::string_view, 1> kKimiModels{"kimi"};

        // Perplexity
        constexpr std::array<std::string_view, 18> kPerplexityModels{
          "auto",
          "sonar",
          "sonar-pro",
          "gpt-5",
          "gpt-5-thinking",
          "gemini",
          "gemini-thinking",
          "sonnet",
          "sonnet-thinking",
          "opus",
          "opus-thinking",
          "grok",
          "grok-thinking",
          "kimi",
          "glm",
          "nemotron",
          "deep-research",
          "council",
        };
        constexpr std::array<alias, 28> kPerplexityAliases{
          {
           {.from = "auto", .to = "pplx_pro"},
           {.from = "best", .to = "pplx_pro"},
           {.from = "sonar", .to = "turbo"},
           {.from = "sonar-pro", .to = "experimental"},
           {.from = "experimental", .to = "experimental"},
           {.from = "gpt-5", .to = "gpt56_terra"},
           {.from = "gpt-5-thinking", .to = "gpt56_terra_thinking"},
           {.from = "gpt-5-sol", .to = "gpt56_sol"},
           {.from = "gpt-5-sol-thinking", .to = "gpt56_sol_thinking"},
           {.from = "gemini", .to = "gemini37flash"},
           {.from = "gemini-thinking", .to = "gemini37flashthinking"},
           {.from = "sonnet", .to = "claude50sonnet"},
           {.from = "sonnet-thinking", .to = "claude50sonnetthinking"},
           {.from = "opus", .to = "claude50opus"},
           {.from = "opus-thinking", .to = "claude50opusthinking"},
           {.from = "grok", .to = "grok46low"},
           {.from = "grok-thinking", .to = "grok46medium"},
           {.from = "kimi", .to = "kimik3thinking"},
           {.from = "glm", .to = "glm_5_2"},
           {.from = "nemotron", .to = "nv_nemotron_3_ultra"},
           {.from = "deep-research", .to = "pplx_alpha"},
           {.from = "research", .to = "pplx_alpha"},
           {.from = "council", .to = "pplx_agentic_research"},
           {.from = "agentic-research", .to = "pplx_agentic_research"},
           {.from = "turbo", .to = "turbo"},
           {.from = "pplx_pro", .to = "pplx_pro"},
           {.from = "pplx_alpha", .to = "pplx_alpha"},
           {.from = "pplx_agentic_research", .to = "pplx_agentic_research"},
           },
        };

        // AvalAI Chat. The site's `model` field is the catalogue `name`, not the
        // `id`; the aliases accept the ids where they differ.
        constexpr std::array<std::string_view, 56> kAvalaiModels{
          "gpt4omini",
          "gpt4o",
          "gpt-6-astra",
          "gpt-6.1-sol",
          "gpt-6-sol",
          "gpt-6-luna",
          "gpt-5.6-sol",
          "gpt-5.6-terra",
          "gpt-5.6-luna",
          "gpt55",
          "gpt54",
          "gpt54mini",
          "gpt54nano",
          "gpt41",
          "gpt41mini",
          "o4mini",
          "gpt-5.3-codex",
          "gemma-4-26b-a4b-it",
          "gemini-2.0-flash",
          "gemini-2.5-flash-lite",
          "gemini-3.1-pro-preview",
          "gemini-2.5-pro",
          "gemini-2.5-flash",
          "gemini-3-flash-preview",
          "gemini-3.5-flash",
          "gemini-3.6-flash",
          "gemini-3.8-flash",
          "gemini-3.7-flash",
          "gemini-3.5-flash-lite",
          "gemini-4-argon",
          "deepseek-chat",
          "deepseek-v4-pro",
          "claude-haiku-4-5",
          "claude-sonnet-4-5",
          "claude-sonnet-4-6",
          "claude-sonnet-5-5",
          "claude-sonnet-5",
          "claude-opus-5-5",
          "claude-opus-5",
          "claude-opus-4-6",
          "claude-opus-4-7",
          "claude-opus-4-8",
          "claude-opus-4-5",
          "claude-haiku-5-5",
          "grok-code-fast-1",
          "grok-4.7",
          "grok-4.5",
          "grok-4.3",
          "grok-4-latest",
          "kimi-k2.7-code",
          "kimi-k3",
          "glm-5.2",
          "glm-5.3",
          "glm-5.3-flash",
          "minimax-m3",
          "qwen3.8-max",
        };
        constexpr std::array<alias, 12> kAvalaiAliases{
          {
           {.from = "auto", .to = "deepseek-chat"},
           {.from = "default", .to = "deepseek-chat"},
           {.from = "gpt-4o-mini", .to = "gpt4omini"},
           {.from = "gpt-4o", .to = "gpt4o"},
           {.from = "gpt-5.5", .to = "gpt55"},
           {.from = "gpt-5.4", .to = "gpt54"},
           {.from = "gpt-5.4-mini", .to = "gpt54mini"},
           {.from = "gpt-5.4-nano", .to = "gpt54nano"},
           {.from = "gpt-4.1", .to = "gpt41"},
           {.from = "gpt-4.1-mini", .to = "gpt41mini"},
           {.from = "o4-mini", .to = "o4mini"},
           {.from = "deepseek-v4.1-flash", .to = "deepseek-chat"},
           },
        };

        // The API variants of the web providers speak an OpenAI-compatible API.
        // Their ids are the vendors' own, not the site-side labels above.
        constexpr std::array<std::string_view, 6> kChatgptApiModels{
          "gpt-5",
          "gpt-5-mini",
          "gpt-4o",
          "gpt-4o-mini",
          "o3",
          "o4-mini",
        };
        constexpr std::array<alias, 4> kChatgptApiAliases{
          {
           {.from = "auto", .to = "gpt-4o"},
           {.from = "default", .to = "gpt-4o"},
           {.from = "chatgpt", .to = "gpt-4o"},
           {.from = "gpt", .to = "gpt-4o"},
           },
        };

        constexpr std::array<std::string_view, 3> kClaudeApiModels{
          "claude-opus-4-1-20250805",
          "claude-sonnet-4-5-20250929",
          "claude-haiku-4-5-20251001",
        };
        constexpr std::array<alias, 8> kClaudeApiAliases{
          {
           {.from = "auto", .to = "claude-sonnet-4-5-20250929"},
           {.from = "default", .to = "claude-sonnet-4-5-20250929"},
           {.from = "sonnet", .to = "claude-sonnet-4-5-20250929"},
           {.from = "sonnet-4-5", .to = "claude-sonnet-4-5-20250929"},
           {.from = "opus", .to = "claude-opus-4-1-20250805"},
           {.from = "opus-4-1", .to = "claude-opus-4-1-20250805"},
           {.from = "haiku", .to = "claude-haiku-4-5-20251001"},
           {.from = "haiku-4-5", .to = "claude-haiku-4-5-20251001"},
           },
        };

        constexpr std::array<std::string_view, 2> kDeepseekApiModels{"deepseek-chat", "deepseek-reasoner"};
        constexpr std::array<alias, 6>            kDeepseekApiAliases{
          {
           {.from = "auto", .to = "deepseek-chat"},
           {.from = "deepseek", .to = "deepseek-chat"},
           {.from = "chat", .to = "deepseek-chat"},
           {.from = "deepseek_chat", .to = "deepseek-chat"},
           {.from = "reasoner", .to = "deepseek-reasoner"},
           {.from = "deepseek_reasoner", .to = "deepseek-reasoner"},
           },
        };

        // The ids GapGPT actually serves (its `/v1/models` list). They are
        // group-specific, so this is a completion/help hint: a stale id fails
        // with the endpoint's own "Available models" list, and `--list` always
        // asks the endpoint.
        constexpr std::array<std::string_view, 40> kGapApiModels{
          "gpt-6.2-sol",
          "gpt-6.2-astra",
          "gpt-6.1-sol",
          "gpt-6.1-terra",
          "gpt-6-sol",
          "gpt-6-astra",
          "gpt-6-luna",
          "gpt-5.6-sol",
          "gpt-5.6-terra",
          "gpt-5.6-luna",
          "gpt-5.6-luna-openai-compact",
          "gpt-5.6-luna-compaction",
          "gpt-5.5",
          "gpt-5.4",
          "gpt-5.3-codex",
          "gpt-image-2",
          "claude-opus-5-5",
          "claude-opus-5",
          "claude-opus-4-8",
          "claude-opus-4-7",
          "claude-opus-4-6",
          "claude-sonnet-5-5",
          "claude-sonnet-5",
          "claude-sonnet-4-6",
          "claude-sonnet-4-5",
          "claude-haiku-5-5",
          "claude-haiku-4-5",
          "claude-fable-5",
          "claude-fable-5-2",
          "claude-fable-5-1",
          "kimi-k3",
          "kimi-3",
          "kimi-2.7",
          "kimi-for-coding",
          "k3",
          "deepseek-v4.1-flash",
          "gapgpt-deepseek-v4.1-flash",
          "deepseek-v4-flash",
          "glm-5.3",
          "glm-5.3-flash",
        };
        constexpr std::array<alias, 15> kGapApiAliases{
          {
           {.from = "gap", .to = "gpt-6.2-sol"},
           {.from = "auto", .to = "deepseek-v4.1-flash"},
           {.from = "gpt", .to = "gpt-6.2-sol"},
           {.from = "sol", .to = "gpt-6.2-sol"},
           {.from = "astra", .to = "gpt-6.2-astra"},
           {.from = "terra", .to = "gpt-6.1-terra"},
           {.from = "luna", .to = "gpt-5.6-luna"},
           {.from = "codex", .to = "gpt-5.3-codex"},
           {.from = "claude", .to = "claude-sonnet-5-5"},
           {.from = "sonnet", .to = "claude-sonnet-5-5"},
           {.from = "opus", .to = "claude-opus-5-5"},
           {.from = "haiku", .to = "claude-haiku-5-5"},
           {.from = "deepseek", .to = "deepseek-v4.1-flash"},
           {.from = "kimi", .to = "kimi-k3"},
           {.from = "glm", .to = "glm-5.3"},
           },
        };

        constexpr std::array<std::string_view, 3> kGeminiApiModels{
          "gemini-2.5-pro",
          "gemini-2.5-flash",
          "gemini-2.5-flash-lite",
        };
        constexpr std::array<alias, 7> kGeminiApiAliases{
          {
           {.from = "auto", .to = "gemini-2.5-flash"},
           {.from = "default", .to = "gemini-2.5-flash"},
           {.from = "gemini", .to = "gemini-2.5-pro"},
           {.from = "pro", .to = "gemini-2.5-pro"},
           {.from = "flash", .to = "gemini-2.5-flash"},
           {.from = "lite", .to = "gemini-2.5-flash-lite"},
           {.from = "flash-lite", .to = "gemini-2.5-flash-lite"},
           },
        };

        constexpr std::array<std::string_view, 3> kGrokApiModels{"grok-4", "grok-3", "grok-3-mini"};
        constexpr std::array<alias, 4>            kGrokApiAliases{
          {
           {.from = "auto", .to = "grok-4"},
           {.from = "grok", .to = "grok-4"},
           {.from = "fast", .to = "grok-3-mini"},
           {.from = "expert", .to = "grok-4"},
           },
        };

        constexpr std::array<std::string_view, 3> kKimiApiModels{
          "kimi-k2-0905-preview",
          "moonshot-v1-8k",
          "moonshot-v1-32k",
        };
        constexpr std::array<alias, 6> kKimiApiAliases{
          {
           {.from = "auto", .to = "kimi-k2-0905-preview"},
           {.from = "kimi", .to = "kimi-k2-0905-preview"},
           {.from = "k2", .to = "kimi-k2-0905-preview"},
           {.from = "moonshot", .to = "moonshot-v1-8k"},
           {.from = "8k", .to = "moonshot-v1-8k"},
           {.from = "32k", .to = "moonshot-v1-32k"},
           },
        };

        constexpr std::array<std::string_view, 5> kPerplexityApiModels{
          "sonar",
          "sonar-pro",
          "sonar-reasoning",
          "sonar-reasoning-pro",
          "sonar-deep-research",
        };
        constexpr std::array<alias, 6> kPerplexityApiAliases{
          {
           {.from = "auto", .to = "sonar"},
           {.from = "perplexity", .to = "sonar"},
           {.from = "pro", .to = "sonar-pro"},
           {.from = "reasoning", .to = "sonar-reasoning"},
           {.from = "deep-research", .to = "sonar-deep-research"},
           {.from = "research", .to = "sonar-deep-research"},
           },
        };

        // The API providers discover their models from the endpoint (`--list`, the
        // server's `/models`), so their static lists are empty.
        constexpr std::array<entry, 21> kEntries{
          {
           {
              .provider      = "avalai",
              .default_model = "deepseek-chat",
              .models        = kAvalaiModels,
              .aliases       = kAvalaiAliases,
            }, {.provider = "chatgpt", .default_model = "auto", .models = kChatgptModels, .aliases = {}},
           {.provider = "claude", .default_model = "auto", .models = kClaudeModels, .aliases = kClaudeAliases},
           {.provider = "dseek", .default_model = "deepseek_reasoner", .models = kDeepseekModels, .aliases = {}},
           {.provider = "gap", .default_model = "A-GAP", .models = kGapModels, .aliases = kGapAliases},
           {.provider = "gemini", .default_model = "auto", .models = kGeminiModels, .aliases = kGeminiAliases},
           {.provider = "grok", .default_model = "fast", .models = kGrokModels, .aliases = {}},
           {.provider = "kimi", .default_model = "kimi", .models = kKimiModels, .aliases = {}},
           {
              .provider      = "perplexity",
              .default_model = "auto",
              .models        = kPerplexityModels,
              .aliases       = kPerplexityAliases,
            }, {
              .provider      = "chatgpt-api",
              .default_model = "gpt-4o",
              .models        = kChatgptApiModels,
              .aliases       = kChatgptApiAliases,
            }, {
              .provider      = "claude-api",
              .default_model = "claude-sonnet-4-5-20250929",
              .models        = kClaudeApiModels,
              .aliases       = kClaudeApiAliases,
            }, {
              .provider      = "dseek-api",
              .default_model = "deepseek-chat",
              .models        = kDeepseekApiModels,
              .aliases       = kDeepseekApiAliases,
            }, {
              .provider      = "gap-api",
              .default_model = "deepseek-v4.1-flash",
              .models        = kGapApiModels,
              .aliases       = kGapApiAliases,
            }, {
              .provider      = "gemini-api",
              .default_model = "gemini-2.5-flash",
              .models        = kGeminiApiModels,
              .aliases       = kGeminiApiAliases,
            }, {.provider = "grok-api", .default_model = "grok-4", .models = kGrokApiModels, .aliases = kGrokApiAliases},
           {
              .provider      = "kimi-api",
              .default_model = "kimi-k2-0905-preview",
              .models        = kKimiApiModels,
              .aliases       = kKimiApiAliases,
            }, {
              .provider      = "perplexity-api",
              .default_model = "sonar",
              .models        = kPerplexityApiModels,
              .aliases       = kPerplexityApiAliases,
            }, {.provider = "avalai-api", .default_model = "deepseek-chat", .models = {}, .aliases = {}},
           {.provider = "lms", .default_model = "", .models = {}, .aliases = {}},
           {.provider = "openai", .default_model = "", .models = {}, .aliases = {}},
           {.provider = "openrouter", .default_model = "openrouter/auto-code", .models = {}, .aliases = {}},
           },
        };

        std::string_view canonical(std::string_view name) {
            if (name.starts_with("chat.")) {
                name.remove_prefix(5);
            } else if (name.starts_with("ai.")) {
                name.remove_prefix(3);
            }
            if (name == "deepseek") {
                return "dseek";
            }
            if (name == "lmstudio") {
                return "lms";
            }
            if (name == "oai") {
                return "openai";
            }
            if (name == "pplx") {
                return "perplexity";
            }
            return name;
        }

    } // namespace

    std::span<entry const> all() {
        return kEntries;
    }

    entry const* find(std::string_view provider) {
        std::string_view const name = canonical(provider);
        for (auto const& item : kEntries) {
            if (item.provider == name) {
                return &item;
            }
        }
        return nullptr;
    }

    std::vector<std::string> list(std::string_view provider) {
        entry const* found = find(provider);
        if (found == nullptr) {
            return {};
        }
        return {found->models.begin(), found->models.end()};
    }

    std::vector<std::string> completion_list(std::string_view provider) {
        entry const* found = find(provider);
        if (found == nullptr) {
            return {};
        }
        std::vector<std::string> out{found->models.begin(), found->models.end()};
        for (auto const& alias : found->aliases) {
            if (alias.from.empty()) {
                continue;
            }
            bool const seen = std::ranges::find(out, alias.from) != out.end();
            if (!seen) {
                out.emplace_back(alias.from);
            }
        }
        return out;
    }

    std::string_view default_model(std::string_view provider) {
        entry const* found = find(provider);
        return found == nullptr ? std::string_view{} : found->default_model;
    }

    bool is_model(std::string_view provider, std::string_view name) {
        entry const* found = find(provider);
        if (found == nullptr) {
            return false;
        }
        for (auto const& model : found->models) {
            if (model == name) {
                return true;
            }
        }
        return resolve_alias(provider, name).has_value();
    }

    std::optional<std::string_view> resolve_alias(std::string_view provider, std::string_view name) {
        entry const* found = find(provider);
        if (found == nullptr) {
            return std::nullopt;
        }
        for (auto const& item : found->aliases) {
            if (item.from == name) {
                return item.to;
            }
        }
        return std::nullopt;
    }

} // namespace dana::ai::models
