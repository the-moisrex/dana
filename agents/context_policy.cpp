#include "context_policy.hpp"

#include "../ai/compaction.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

namespace dana::agents {

    namespace {

        constexpr std::string_view kTruncatedHeadMarker = "\n[... excerpt truncated ...]\n";
        constexpr std::string_view kTruncatedTailMarker = "[... earlier excerpt omitted ...]\n";

        std::string bounded_head(std::string_view text, std::size_t max_bytes) {
            if (max_bytes == 0) {
                return {};
            }
            if (text.size() <= max_bytes) {
                return std::string(text);
            }
            if (max_bytes <= kTruncatedHeadMarker.size()) {
                return std::string(text.substr(0, max_bytes));
            }
            std::string out(text.substr(0, max_bytes - kTruncatedHeadMarker.size()));
            out += kTruncatedHeadMarker;
            return out;
        }

        std::string bounded_tail(std::string_view text, std::size_t max_bytes) {
            if (max_bytes == 0) {
                return {};
            }
            if (text.size() <= max_bytes) {
                return std::string(text);
            }
            if (max_bytes <= kTruncatedTailMarker.size()) {
                return std::string(text.substr(text.size() - max_bytes));
            }
            std::string out(kTruncatedTailMarker);
            out += text.substr(text.size() - (max_bytes - kTruncatedTailMarker.size()));
            return out;
        }

        std::size_t estimate_history_tokens(ai::conversation const& chat) {
            std::size_t tokens  = 0;
            auto const& history = chat.history();
            if (!history.is_array()) {
                return tokens;
            }
            for (auto const& entry : history) {
                if (!entry.is_object()) {
                    continue;
                }
                tokens += ai::compaction::estimate_tokens(entry.value("role", ""));
                tokens += ai::compaction::estimate_tokens(entry.value("text", ""));
                tokens += 4;
            }
            return tokens;
        }

        void
        append_section(std::string& out, std::string_view heading, std::string_view body, std::size_t cap, bool tail) {
            if (body.empty() || cap == 0) {
                return;
            }
            out += heading;
            out += tail ? bounded_tail(body, cap) : bounded_head(body, cap);
            if (!out.ends_with('\n')) {
                out += '\n';
            }
            out += '\n';
        }

    } // namespace

    std::string build_chat_handoff(chat_handoff_input const& input) {
        std::string const header =
          "# Continuation in a fresh chat\n\n"
          "You are continuing an existing task in a fresh chat because the previous chat reached its context "
          "limit. This is a bounded excerpt of the prior work, not the original transcript. Continue from where "
          "it stopped; do not repeat completed work.\n\n";
        if (input.max_bytes == 0) {
            return {};
        }
        if (header.size() >= input.max_bytes) {
            return std::string(header.substr(0, input.max_bytes));
        }

        std::size_t const remaining  = input.max_bytes - header.size();
        // Allocate the remaining space across the sections, preserving the task
        // and next step while giving the most room to setup/evidence.
        std::size_t const setup_cap  = remaining * 28 / 100;
        std::size_t const task_cap   = remaining * 16 / 100;
        std::size_t const answer_cap = remaining * 18 / 100;
        std::size_t const recent_cap = remaining * 26 / 100;
        std::size_t const next_cap =
          remaining > setup_cap + task_cap + answer_cap + recent_cap
            ? remaining - setup_cap - task_cap - answer_cap - recent_cap
            : 0;

        std::string out = header;
        append_section(out, "## Setup for this chat\n\n", input.setup, setup_cap, false);
        append_section(out, "## Original task\n\n", input.original_task, task_cap, false);
        append_section(out, "## Latest answer\n\n", input.last_answer, answer_cap, false);
        append_section(out, "## Recent tool results\n\n", input.recent_tool_blocks, recent_cap, true);
        append_section(out, "## Next step\n\n", input.next_step, next_cap, false);
        if (out.size() > input.max_bytes) {
            out.resize(input.max_bytes);
        }
        return out;
    }

    std::function<std::string(std::string_view)> make_api_summarizer(ai::sink_session const& session) {
        if (session.instance == nullptr || !session.chat || !session.chat->native_tools()) {
            return {};
        }
        return ai::make_summarizer(
          *session.instance,
          session.match,
          session.chat->model(),
          session.options.context_tokens,
          session.options.reserved_completion);
    }

    chat_context_policy::chat_context_policy(
      std::size_t context_tokens,
      std::size_t reserved_completion,
      std::size_t safety_margin,
      std::size_t max_handoffs)
      : m_context_tokens(context_tokens),
        m_reserved_completion(reserved_completion),
        m_safety_margin(safety_margin),
        m_max_handoffs(max_handoffs) {}

    std::size_t chat_context_policy::budget_tokens() const noexcept {
        return m_context_tokens != 0 ? m_context_tokens : ai::compaction::default_context_tokens(false);
    }

    std::size_t chat_context_policy::available_tokens() const noexcept {
        std::size_t const budget = budget_tokens();
        std::size_t const fixed  = m_reserved_completion + m_safety_margin;
        return budget > fixed ? budget - fixed : 0;
    }

    std::size_t chat_context_policy::handoff_max_bytes() const noexcept {
        std::size_t const bytes = available_tokens() * 3 / 2;
        return std::max<std::size_t>(bytes, kMinHandoffBytes);
    }

    bool chat_context_policy::proactive_needed(ai::conversation const& chat, std::string_view next_prompt) const {
        auto const& history = chat.history();
        if (!history.is_array() || history.empty()) {
            return false;
        }
        std::size_t const available = available_tokens();
        if (available == 0) {
            return false;
        }
        std::size_t const estimated = estimate_history_tokens(chat) + ai::compaction::estimate_tokens(next_prompt);
        return estimated > available;
    }

} // namespace dana::agents
