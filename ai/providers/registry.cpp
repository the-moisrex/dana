#include "registry.hpp"

#include <algorithm>
#include <cstdio>
#include <map>
#include <print>
#include <string>

namespace dana::ai {

    namespace {

        std::map<std::string, std::unique_ptr<provider>>& store() {
            static std::map<std::string, std::unique_ptr<provider>> providers;
            return providers;
        }

    } // namespace

    bool register_provider(std::unique_ptr<provider> value) noexcept try {
        if (!value) {
            return false;
        }
        std::string const name = value->info().name;
        store()[name]          = std::move(value);
        return true;
    } catch (...) {
        std::println(stderr, "Failed to register provider: {}", value->info().name);
        return false;
    }

    provider* find_provider(std::string_view name) {
        auto const it = store().find(std::string(name));
        return it == store().end() ? nullptr : it->second.get();
    }

    std::vector<provider*> all_providers() {
        std::vector<provider*> out;
        out.reserve(store().size());
        for (auto const& [name, value] : store()) {
            out.push_back(value.get());
        }
        return out;
    }

    namespace {

        bool is_web_provider(std::string_view name) {
            return name == "avalai" || name == "chatgpt" || name == "claude" || name == "dseek" || name == "gap" ||
                   name == "gemini" || name == "grok" || name == "kimi" || name == "perplexity";
        }

        std::string_view provider_alias(std::string_view name) {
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

    std::optional<std::string> canonical_provider(std::string_view name) {
        // `chat.<name>` always means the browser-session provider, while
        // `ai.<name>` means the API variant when the provider has one. A bare
        // name keeps its historical meaning (the web provider).
        bool const chat_family = name.starts_with("chat.");
        bool const api_family  = name.starts_with("ai.");
        if (chat_family) {
            name.remove_prefix(5);
        } else if (api_family) {
            name.remove_prefix(3);
        }
        name = provider_alias(name);
        if (find_provider(name) != nullptr) {
            if (api_family && is_web_provider(name)) {
                std::string api_name{name};
                api_name += "-api";
                if (find_provider(api_name) != nullptr) {
                    return api_name;
                }
            }
            return std::string(name);
        }
        return std::nullopt;
    }

} // namespace dana::ai
