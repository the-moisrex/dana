// The API variants of the web providers.
//
// A web provider (`chat.gap`, `chat.claude`, …) drives the vendor's site through
// a browser session. The matching `ai.*` prompt talks to the vendor's
// OpenAI-compatible HTTP API instead; the provider name carries an `-api`
// suffix so the two keep separate sessions, state files and facts.
//
// Every vendor here exposes an OpenAI-compatible endpoint (Anthropic added one
// at /v1, Gemini at /v1beta/openai), so the shared openai_compat engine does
// the work and only the endpoint, key and model catalogue differ.

#include "../models.hpp"
#include "core/strings.hpp"
#include "openai_compat.hpp"
#include "registry.hpp"

#include <cstdlib>
#include <stdexcept>
#include <string>
#include <string_view>

namespace dana::ai {

    namespace {

        // todo: I have a todo to make this general and make use of it; when that happens, this would be a duplicate
        std::string env_value(std::string_view name) {
            std::string key(name);
            char const* raw = std::getenv(key.c_str());
            return raw == nullptr ? std::string{} : std::string(raw);
        }

        using dana::text::trim;

        struct api_variant : openai_compat {
            api_variant(
              std::string_view const name,
              std::string_view const label,
              std::string_view const default_base_url,
              std::string_view const base_url_env,
              std::string_view const key_env,
              std::string_view const model_env,
              bool const             preserve_base)
              : openai_compat(provider_info{
                  .name                = std::string(name),
                  .label               = std::string(label),
                  .origin              = std::string(default_base_url),
                  .session_target      = "",
                  .default_model       = std::string(models::default_model(name)),
                  .models              = models::list(name),
                  .inline_limit        = 16UL * 1024UL * 1024UL,
                  .needs_session       = false,
                  .api                 = true,
                  .local               = false,
                  .recordable          = false,
                  .prompt_file_upload  = false,
                  .auto_attach_by_size = false,
                  .discovers_model     = false,
                  .base_url            = "",
                  .base_url_env        = std::string(base_url_env),
                  .key_env             = std::string(key_env),
                  .model_env           = std::string(model_env),
                  .default_base_url    = std::string(default_base_url),
                }),
                preserve_base_(preserve_base) {
                // DeepSeek's reasoning models require the assistant reasoning to
                // be replayed with the tool-call turn.
                m_info.reasoning_replay = name == "dseek-api";
            }

            std::string base_url(std::string_view const requested) override {
                std::string text = trim(requested);
                if (text.empty() && !m_info.base_url_env.empty()) {
                    text = trim(env_value(m_info.base_url_env));
                }
                if (text.empty()) {
                    text = m_info.default_base_url;
                }
                if (preserve_base_) {
                    while (!text.empty() && text.back() == '/') {
                        text.pop_back();
                    }
                    if (!text.contains("://")) {
                        text = "http://" + text;
                    }
                    return text;
                }
                return normalise_base(text);
            }

            std::vector<std::pair<std::string, std::string>> headers(std::string_view const key,
                                                                     std::string_view const base = {}) override {
                auto out = openai_compat::headers(key, base);
                if (api_key(key).empty()) {
                    throw std::runtime_error("no API key: set " + m_info.key_env + " or pass --api-key");
                }
                return out;
            }

            std::string resolve_model(std::string_view requested, std::string_view /*base*/) override {
                std::string wanted = trim(requested);
                if (wanted.empty() && !m_info.model_env.empty()) {
                    wanted = trim(env_value(m_info.model_env));
                }
                if (wanted.empty()) {
                    wanted = m_info.default_model;
                }
                if (wanted.empty()) {
                    throw std::runtime_error("choose a model with -m/--model or " + m_info.model_env + "=… (`ai." +
                                             m_info.name + " --list` shows what the endpoint offers)");
                }
                if (auto const alias = models::resolve_alias(m_info.name, wanted)) {
                    if (!alias->empty()) {
                        return std::string(*alias);
                    }
                    return m_info.default_model;
                }
                return wanted;
            }

          private:
            bool preserve_base_ = false;
        };

    } // namespace

    // Registration runs at static-init time; a failed allocation aborts the
    // provider catalog rather than silently dropping it.
    // NOLINTBEGIN(bugprone-throwing-static-initialization)
    [[maybe_unused]] bool const chatgpt_api_registered = register_provider(std::make_unique<api_variant>(
      "chatgpt-api",
      "the OpenAI API (ChatGPT)",
      "https://api.openai.com/v1",
      "OPENAI_BASE_URL",
      "OPENAI_API_KEY",
      "OPENAI_MODEL",
      false));

    [[maybe_unused]] bool const claude_api_registered = register_provider(std::make_unique<api_variant>(
      "claude-api",
      "the Claude API",
      "https://api.anthropic.com/v1",
      "ANTHROPIC_BASE_URL",
      "ANTHROPIC_API_KEY",
      "ANTHROPIC_MODEL",
      false));

    [[maybe_unused]] bool const dseek_api_registered = register_provider(std::make_unique<api_variant>(
      "dseek-api",
      "the DeepSeek API",
      "https://api.deepseek.com/v1",
      "DEEPSEEK_BASE_URL",
      "DEEPSEEK_API_KEY",
      "DEEPSEEK_MODEL",
      false));

    [[maybe_unused]] bool const gap_api_registered = register_provider(std::make_unique<api_variant>(
      "gap-api",
      "the GapGPT API",
      "https://api.gapgpt.ir/v1",
      "GAPGPT_BASE_URL",
      "GAPGPT_API_KEY",
      "GAPGPT_MODEL",
      false));

    [[maybe_unused]] bool const gemini_api_registered = register_provider(std::make_unique<api_variant>(
      "gemini-api",
      "the Gemini API",
      "https://generativelanguage.googleapis.com/v1beta/openai",
      "GEMINI_BASE_URL",
      "GEMINI_API_KEY",
      "GEMINI_MODEL",
      true));

    [[maybe_unused]] bool const grok_api_registered = register_provider(std::make_unique<api_variant>(
      "grok-api",
      "the xAI API (Grok)",
      "https://api.x.ai/v1",
      "XAI_BASE_URL",
      "XAI_API_KEY",
      "XAI_MODEL",
      false));

    [[maybe_unused]] bool const kimi_api_registered = register_provider(std::make_unique<api_variant>(
      "kimi-api",
      "the Moonshot API (Kimi)",
      "https://api.moonshot.cn/v1",
      "MOONSHOT_BASE_URL",
      "MOONSHOT_API_KEY",
      "MOONSHOT_MODEL",
      false));

    [[maybe_unused]] bool const perplexity_api_registered = register_provider(std::make_unique<api_variant>(
      "perplexity-api",
      "the Perplexity API",
      "https://api.perplexity.ai",
      "PERPLEXITY_BASE_URL",
      "PERPLEXITY_API_KEY",
      "PERPLEXITY_MODEL",
      true));

    [[maybe_unused]] bool const avalai_api_registered = register_provider(std::make_unique<api_variant>(
      "avalai-api",
      "the AvalAI API",
      "https://api.avalai.ir/v1",
      "AVALAI_BASE_URL",
      "AVALAI_API_KEY",
      "AVALAI_MODEL",
      false));
    // NOLINTEND(bugprone-throwing-static-initialization)

} // namespace dana::ai
