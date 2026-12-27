#include "uri.hpp"

#include <array>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

namespace dana::lsp {

    namespace {

        [[nodiscard]] bool is_unreserved(std::uint8_t c) {
            return std::isalnum(c) != 0 || c == '-' || c == '.' || c == '_' || c == '~';
        }

        [[nodiscard]] int hex_value(char c) {
            if (c >= '0' && c <= '9') {
                return c - '0';
            }
            if (c >= 'a' && c <= 'f') {
                return c - 'a' + 10;
            }
            if (c >= 'A' && c <= 'F') {
                return c - 'A' + 10;
            }
            return -1;
        }

    } // namespace

    std::string percent_encode(std::string_view text) {
        static constexpr std::array<char, 16>
                    hex{'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'A', 'B', 'C', 'D', 'E', 'F'};
        std::string out;
        out.reserve(text.size());
        for (char const ch : text) {
            auto const c = static_cast<std::uint8_t>(ch);
            if (is_unreserved(c) || c == '/' || c == ':') {
                out.push_back(ch);
            } else {
                out.push_back('%');
                out.push_back(hex.at((static_cast<unsigned>(c) >> 4U) & 0x0FU));
                out.push_back(hex.at(static_cast<unsigned>(c) & 0x0FU));
            }
        }
        return out;
    }

    std::string percent_decode(std::string_view text) {
        std::string out;
        out.reserve(text.size());
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] == '%' && i + 2 < text.size()) {
                auto const high = hex_value(text[i + 1]);
                auto const low  = hex_value(text[i + 2]);
                if (high >= 0 && low >= 0) {
                    out.push_back(static_cast<char>((static_cast<unsigned>(high) << 4U) | static_cast<unsigned>(low)));
                    i += 2;
                    continue;
                }
            }
            out.push_back(text[i]);
        }
        return out;
    }

    std::string path_to_uri(std::filesystem::path const& path) {
        std::error_code ec;
        auto const      absolute = std::filesystem::absolute(path, ec);
        auto const      chosen   = ec ? path : absolute;
        return "file://" + percent_encode(chosen.generic_string());
    }

    std::optional<std::filesystem::path> uri_to_path(std::string_view uri) {
        constexpr std::string_view prefix = "file://";
        if (!uri.starts_with(prefix)) {
            return std::nullopt;
        }
        std::string_view rest = uri.substr(prefix.size());

        // file:///path -> rest starts with '/'. A non-empty authority
        // (file://host/path) is only accepted for localhost.
        if (!rest.empty() && rest.front() != '/') {
            auto const slash = rest.find('/');
            if (slash == std::string_view::npos) {
                return std::nullopt;
            }
            auto const host = rest.substr(0, slash);
            if (host != "localhost") {
                return std::nullopt;
            }
            rest = rest.substr(slash);
        }

        auto decoded = percent_decode(rest);
        if (decoded.empty()) {
            return std::nullopt;
        }
        return std::filesystem::path(std::move(decoded));
    }

} // namespace dana::lsp
