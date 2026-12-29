#include "handoff.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::ai::handoff {

    namespace {

        bool is_space(char const c) {
            return c == '\n' || c == '\r' || c == ' ' || c == '\t';
        }

        std::string_view trim_view(std::string_view text) {
            while (!text.empty() && is_space(text.front())) {
                text.remove_prefix(1);
            }
            while (!text.empty() && is_space(text.back())) {
                text.remove_suffix(1);
            }
            return text;
        }

        std::string role_label(std::string_view role) {
            if (role.empty()) {
                return "Message";
            }
            std::string out(role);
            out.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(out.front())));
            return out;
        }

        // Chat agents embed their setup and tool catalog in the first user
        // turn. Keep only the `# Task` body when that marker is present so the
        // handoff carries the actual task rather than the agent preamble.
        std::string clean_user_text(std::string_view text) {
            auto const marker = text.find("# Task\n\n");
            if (marker == std::string_view::npos) {
                return std::string(text);
            }
            auto body = text.substr(marker + std::string_view{"# Task\n\n"}.size());
            for (std::string_view const tail :
                 {
                   std::string_view{"\n\nThis session HAS the edit"},
                   std::string_view{"\n\nThis session has NO editing tools"},
                   std::string_view{"\n\nTo act, reply with a fenced"},
                 })
            {
                if (auto const at = body.find(tail); at != std::string_view::npos) {
                    body = body.substr(0, at);
                    break;
                }
            }
            body = trim_view(body);
            return body.empty() ? std::string(text) : std::string(body);
        }

        std::string render_turn(conversation_store::turn const& turn) {
            std::string text = turn.role == "user" ? clean_user_text(turn.text) : turn.text;
            text             = std::string(trim_view(text));
            if (text.empty()) {
                return {};
            }
            std::string block  = "### ";
            block             += role_label(turn.role);
            block             += "\n\n";
            block             += text;
            block             += "\n\n";
            return block;
        }

        std::string omission_marker(std::size_t count) {
            return std::format("[... {} earlier turn{} omitted ...]\n\n", count, count == 1 ? "" : "s");
        }

        std::string truncate_block(std::string block, std::size_t budget) {
            constexpr std::string_view marker = "\n[... truncated ...]\n";
            if (block.size() <= budget) {
                return block;
            }
            if (budget <= marker.size()) {
                block.resize(budget);
                return block;
            }
            block.resize(budget - marker.size());
            block += marker;
            return block;
        }

    } // namespace

    std::string trailing_instruction(std::string_view const chain_text, std::string_view previous_answer) {
        while (!previous_answer.empty() && (previous_answer.back() == '\n' || previous_answer.back() == '\r')) {
            previous_answer.remove_suffix(1);
        }
        if (previous_answer.empty() || !chain_text.starts_with(previous_answer)) {
            return std::string(trim_view(chain_text));
        }
        auto rest = chain_text.substr(previous_answer.size());
        if (!rest.empty() && !is_space(rest.front())) {
            return std::string(trim_view(chain_text));
        }
        while (!rest.empty() && is_space(rest.front())) {
            rest.remove_prefix(1);
        }
        return std::string(trim_view(rest));
    }

    std::string render(conversation_store::conversation const& source,
                       std::string_view const                  next_step,
                       std::size_t const                       max_bytes) {
        if (max_bytes == 0) {
            return {};
        }

        std::string const provider  = source.provider.empty() ? std::string{"AI"} : source.provider;
        std::string       header    = "# Handoff from ";
        header                     += provider;
        if (!source.model.empty()) {
            header += " (";
            header += source.model;
            header += ")";
        }
        header += "\n\n";
        header += "You are continuing work from an earlier ";
        header += provider;
        header += " conversation. This is a bounded transcript of that conversation, not a\n";
        header += "live session. Continue from where it stopped; do not repeat completed work.\n\n";
        header += "## Transcript\n\n";

        std::string const step    = next_step.empty() ? std::string{kDefaultNextStep} : std::string(next_step);
        std::string       footer  = "## Next step\n\n";
        footer                   += step;
        if (!footer.ends_with('\n')) {
            footer += '\n';
        }

        std::vector<std::string> blocks;
        blocks.reserve(source.turns.size());
        std::size_t total = 0;
        for (auto const& turn : source.turns) {
            auto block = render_turn(turn);
            if (block.empty()) {
                continue;
            }
            total += block.size();
            blocks.push_back(std::move(block));
        }

        std::string const fixed = header + footer;
        if (fixed.size() >= max_bytes) {
            std::string out = fixed;
            out.resize(max_bytes);
            return out;
        }
        std::size_t const available = max_bytes - fixed.size();

        std::string transcript;
        if (blocks.empty()) {
            transcript = "(no saved turns)\n\n";
        } else if (total <= available) {
            for (auto const& block : blocks) {
                transcript += block;
            }
        } else if (blocks.front().size() > available) {
            transcript = truncate_block(blocks.front(), available);
        } else {
            constexpr std::size_t marker_reserve = 64;
            std::size_t           head           = 1;
            std::size_t           tail           = blocks.size();
            std::size_t           used           = blocks.front().size();
            while (tail > head) {
                bool const        last_remaining = tail - 1 == head;
                std::size_t const needed         = blocks[tail - 1].size() + (last_remaining ? 0 : marker_reserve);
                if (used + needed > available) {
                    break;
                }
                --tail;
                used += blocks[tail].size();
            }
            transcript                += blocks.front();
            std::size_t const omitted  = tail - head;
            if (omitted > 0) {
                transcript += omission_marker(omitted);
            }
            for (std::size_t i = tail; i < blocks.size(); ++i) {
                transcript += blocks[i];
            }
        }

        std::string out = header + transcript + footer;
        if (out.size() > max_bytes) {
            out.resize(max_bytes);
        }
        return out;
    }

} // namespace dana::ai::handoff
