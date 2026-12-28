#include "title.hpp"

#include "../core/strings.hpp"
#include "../runtime/title.hpp"
#include "cli.hpp"
#include "providers/provider.hpp"
#include "providers/registry.hpp"
#include "session.hpp"

#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace dana::ai {

    namespace {

        [[nodiscard]] bool starts_with_ci(std::string_view text, std::string_view prefix) {
            if (text.size() < prefix.size()) {
                return false;
            }
            for (std::size_t index = 0; index < prefix.size(); ++index) {
                auto const lhs = static_cast<char>(std::tolower(static_cast<std::uint8_t>(text.at(index))));
                auto const rhs = static_cast<char>(std::tolower(static_cast<std::uint8_t>(prefix.at(index))));
                if (lhs != rhs) {
                    return false;
                }
            }
            return true;
        }

        [[nodiscard]] std::string_view strip_wrapping(std::string_view text, char const quote) {
            while (text.size() >= 2 && text.front() == quote && text.back() == quote) {
                text.remove_prefix(1);
                text.remove_suffix(1);
                text = text::trim_view(text);
            }
            return text;
        }

    } // namespace

    std::string parse_title_answer(std::string_view answer) {
        std::string_view text = text::trim_view(answer);
        if (text.empty()) {
            return {};
        }
        // Use the first non-empty line: models sometimes add a note after it.
        while (!text.empty()) {
            auto const             newline = text.find('\n');
            std::string_view const line    = text::trim_view(text.substr(0, newline));
            if (!line.empty()) {
                text = line;
                break;
            }
            if (newline == std::string_view::npos) {
                return {};
            }
            text.remove_prefix(newline + 1);
            text = text::trim_view(text);
        }
        // Drop a leading Markdown heading or "Title:" label.
        while (!text.empty() && text.front() == '#') {
            text.remove_prefix(1);
        }
        text                                   = text::trim_view(text);
        constexpr std::string_view title_label = "title:";
        if (starts_with_ci(text, title_label)) {
            text.remove_prefix(title_label.size());
            text = text::trim_view(text);
        }
        text = strip_wrapping(text, '"');
        text = strip_wrapping(text, '\'');
        text = strip_wrapping(text, '`');
        while (!text.empty() && (text.back() == '.' || text.back() == ':' || text.back() == ';')) {
            text.remove_suffix(1);
        }
        return truncate_title(text);
    }

    std::string
    generate_title(std::string_view const provider_name, std::string_view const model, std::string_view const context) {
        if (provider_name.empty() || context.empty()) {
            return {};
        }
        try {
            auto const canonical = canonical_provider(provider_name);
            if (!canonical) {
                return {};
            }
            provider* const instance = find_provider(*canonical);
            if (instance == nullptr) {
                return {};
            }

            session::match match;
            if (instance->info().needs_session) {
                session::options const session_options;
                auto const             found = session::load(instance->info().session_target, session_options);
                if (!found) {
                    return {};
                }
                match = *found;
            }

            std::string const resolved = instance->resolve_model(model, instance->info().default_base_url);

            open_options open;
            open.system =
              "You write short session titles. Given the user's first request and any assistant output, reply with "
              "a concise 2-6 word title in sentence case. No quotes, no trailing punctuation, no explanation.";
            open.model      = resolved;
            auto const chat = instance->open(match, resolved, open);

            turn_options turn;
            turn.no_color  = true;
            auto const out = [](std::string_view) {};
            auto const err = [](std::string_view) {};

            std::string prompt = "Write a short title for this session:\n\n";
            prompt.append(context);
            auto const result = run_turn(*chat, *instance, prompt, turn, out, err);
            if (result.status != 0) {
                return {};
            }
            return parse_title_answer(result.answer);
        } catch (...) {
            return {};
        }
    }

} // namespace dana::ai
