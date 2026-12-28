

#include "chain.hpp"

#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::tui::detail {

    std::vector<std::string> chain_tokens(std::string_view text) {
        std::vector<std::string> tokens;
        std::string              current;
        bool                     in_single = false;
        bool                     in_double = false;
        bool                     escaped   = false;
        bool                     have      = false;
        auto const               flush     = [&] {
            if (have) {
                tokens.push_back(std::move(current));
                current.clear();
                have = false;
            }
        };
        for (char const character : text) {
            if (escaped) {
                current += character;
                escaped  = false;
                have     = true;
                continue;
            }
            if (in_double && character == '\\') {
                escaped = true;
                continue;
            }
            if (!in_double && character == '\'') {
                in_single = !in_single;
                have      = true;
                continue;
            }
            if (!in_single && character == '"') {
                in_double = !in_double;
                have      = true;
                continue;
            }
            if (!in_single && !in_double && std::isspace(static_cast<std::uint8_t>(character)) != 0) {
                flush();
                continue;
            }
            current += character;
            have     = true;
        }
        flush();
        return tokens;
    }

    std::vector<chain_token> chain_tokens_quoted(std::string_view text) {
        std::vector<chain_token> tokens;
        std::string              current;
        bool                     in_single = false;
        bool                     in_double = false;
        bool                     escaped   = false;
        bool                     have      = false;
        bool                     quoted    = false;
        auto const               flush     = [&] {
            if (have) {
                tokens.push_back(chain_token{.text = std::move(current), .quoted = quoted});
                current.clear();
                have   = false;
                quoted = false;
            }
        };
        for (char const character : text) {
            if (escaped) {
                current += character;
                escaped  = false;
                have     = true;
                continue;
            }
            if (in_double && character == '\\') {
                escaped = true;
                continue;
            }
            if (!in_double && character == '\'') {
                in_single = !in_single;
                have      = true;
                quoted    = true;
                continue;
            }
            if (!in_single && character == '"') {
                in_double = !in_double;
                have      = true;
                quoted    = true;
                continue;
            }
            if (!in_single && !in_double && std::isspace(static_cast<std::uint8_t>(character)) != 0) {
                flush();
                continue;
            }
            current += character;
            have     = true;
        }
        flush();
        return tokens;
    }

    std::vector<std::string> split_script_lines(std::string_view script) {
        std::vector<std::string> lines;
        std::string              current;
        bool                     in_single = false;
        bool                     in_double = false;
        bool                     escaped   = false;
        for (char const character : script) {
            if (escaped) {
                current += character;
                escaped  = false;
                continue;
            }
            if (in_double && character == '\\') {
                current += character;
                escaped  = true;
                continue;
            }
            if (!in_double && character == '\'') {
                in_single  = !in_single;
                current   += character;
                continue;
            }
            if (!in_single && character == '"') {
                in_double  = !in_double;
                current   += character;
                continue;
            }
            if (!in_single && !in_double && character == '\n') {
                lines.push_back(std::move(current));
                current.clear();
                continue;
            }
            current += character;
        }
        if (!current.empty()) {
            lines.push_back(std::move(current));
        }
        return lines;
    }

    std::string bang_to_cli(std::string_view text) {
        if (text.empty() || text.front() != '!') {
            return std::string(text);
        }
        std::string_view const rest = text.substr(1);
        if (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) {
            return ".cli" + std::string(rest);
        }
        return ".cli " + std::string(rest);
    }

    std::optional<std::string> note_content(std::string_view text) {
        auto const tokens = chain_tokens_quoted(text);
        if (tokens.empty() || tokens.front().text != ".note") {
            return std::nullopt;
        }
        std::vector<std::string> parts;
        for (std::size_t index = 1; index < tokens.size(); ++index) {
            auto const& token = tokens.at(index);
            if (!token.quoted) {
                if (token.text == "--prepend" || token.text == "-p") {
                    continue;
                }
                if (token.text == "--head") {
                    if (index + 1 < tokens.size()) {
                        ++index;
                    }
                    continue;
                }
                if (!token.text.empty() && token.text.front() == '.') {
                    return std::nullopt;
                }
            }
            parts.push_back(token.text);
        }
        if (parts.empty()) {
            return std::nullopt;
        }
        std::string out;
        for (auto const& part : parts) {
            if (!out.empty()) {
                out += ' ';
            }
            out += part;
        }
        return out;
    }

} // namespace dana::tui::detail
