#include "question.hpp"

#include "ask_bridge.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <string>
#include <string_view>
#include <vector>
#include <cstdint>

namespace dana::question {

    namespace {

        std::string trim(std::string_view text) {
            std::size_t begin = 0;
            std::size_t end   = text.size();
            while (begin < end && std::isspace(static_cast<std::uint8_t>(text[begin])) != 0) {
                ++begin;
            }
            while (end > begin && std::isspace(static_cast<std::uint8_t>(text[end - 1])) != 0) {
                --end;
            }
            return std::string{text.substr(begin, end - begin)};
        }

        // Split a comma-separated selection ("1,3") into 0-based indexes. The
        // result is deduplicated and bounded by `count`; anything unparsable is
        // ignored so a typo never selects a question's whole option list.
        std::vector<std::size_t> parse_selection(std::string_view text, std::size_t count) {
            std::vector<std::size_t> indexes;
            std::size_t              start = 0;
            while (start <= text.size()) {
                auto const comma = text.find(',', start);
                auto const part =
                  trim(text.substr(start, comma == std::string_view::npos ? std::string_view::npos : comma - start));
                if (!part.empty()) {
                    try {
                        auto const number = static_cast<std::size_t>(std::stoul(part));
                        if (number >= 1 && number <= count) {
                            auto const index = number - 1;
                            if (indexes.end() == std::ranges::find(indexes, index)) {
                                indexes.push_back(index);
                            }
                        }
                    } catch (std::exception const&) {
                        // A non-numeric token is ignored; the user can retry.
                    }
                }
                if (comma == std::string_view::npos) {
                    break;
                }
                start = comma + 1;
            }
            return indexes;
        }

        bool read_line(std::FILE* tty, std::string& out) {
            std::array<char, 1024> line{};
            if (std::fgets(line.data(), static_cast<int>(line.size()), tty) == nullptr) {
                return false;
            }
            out = trim(line.data());
            return true;
        }

    } // namespace

    std::optional<answer> tty_ask(std::vector<item> const& items) {
        // A chain child asks the editor through its parent, not the shared TTY.
        if (ask_bridge::available()) {
            return ask_bridge::ask_question(items);
        }
        std::FILE* tty = std::fopen("/dev/tty", "r+");
        if (tty == nullptr) {
            return std::nullopt;
        }

        answer result;
        result.selected.resize(items.size());
        result.custom.resize(items.size());

        for (std::size_t index = 0; index < items.size(); ++index) {
            auto const& asked = items[index];
            std::fprintf(tty, "\n%s\n%s\n", asked.header.c_str(), asked.question.c_str());
            for (std::size_t option = 0; option < asked.options.size(); ++option) {
                std::fprintf(tty,
                             "  %zu) %s%s%s\n",
                             option + 1,
                             asked.options[option].label.c_str(),
                             asked.options[option].description.empty() ? "" : " — ",
                             asked.options[option].description.c_str());
            }
            std::fprintf(tty, "answer (number%s, text, or 'cancel') > ", asked.multiple ? "s, comma-separated" : "");

            std::string line;
            if (!read_line(tty, line)) {
                std::fclose(tty);
                return std::nullopt;
            }
            if (line == "cancel" || line == "q" || line == "quit") {
                std::fclose(tty);
                return std::nullopt;
            }
            if (line.empty()) {
                continue;
            }

            auto const indexes = parse_selection(line, asked.options.size());
            if (indexes.empty()) {
                // Free-form answer.
                result.custom[index] = line;
                continue;
            }
            if (!asked.multiple && indexes.size() > 1) {
                result.selected[index].push_back(asked.options[indexes.front()].label);
                continue;
            }
            for (auto const selected : indexes) {
                result.selected[index].push_back(asked.options[selected].label);
            }
        }

        std::fclose(tty);
        return result;
    }

} // namespace dana::question
