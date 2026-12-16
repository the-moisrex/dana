#pragma once

// Agent-owned context management. Two separate strategies live here:
//
// - API/native sessions compact their structured transcript with the provider
//   summarizer wired into `loop_options::summarize`.
// - Chat sessions cannot rewrite site-owned history; when their context fills
//   up the agent opens a fresh chat seeded with an explicit continuation
//   handoff. The handoff is a bounded excerpt, not a compaction summary.

#include "../ai/cli.hpp"
#include "../ai/sink_session.hpp"

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

namespace dana::agents {

    inline constexpr std::size_t kChatHandoffMaxBytes       = std::size_t{24} * 1024;
    inline constexpr std::size_t kDefaultReservedCompletion = 4096;
    inline constexpr std::size_t kDefaultSafetyMargin       = 1024;
    inline constexpr std::size_t kMinHandoffBytes           = 512;

    struct [[nodiscard]] chat_handoff_input {
        // Agent instructions and the chat tool catalog (the new chat has not
        // seen the old first message).
        std::string_view setup;
        std::string_view original_task;
        std::string_view last_answer;
        std::string_view recent_tool_blocks;
        std::string_view next_step;
        std::size_t      max_bytes = kChatHandoffMaxBytes;
    };

    // Build the first message of a fresh chat. The result is bounded by
    // `input.max_bytes` and always states that it is a continuation excerpt.
    [[nodiscard]] std::string build_chat_handoff(chat_handoff_input const& input);

    // Build the native/API compaction summarizer from an opened session. Empty
    // when the session is not native or has no provider.
    [[nodiscard]] std::function<std::string(std::string_view)> make_api_summarizer(ai::sink_session const& session);

    struct [[nodiscard]] chat_context_policy {
        explicit chat_context_policy(
          std::size_t context_tokens      = 0,
          std::size_t reserved_completion = kDefaultReservedCompletion,
          std::size_t safety_margin       = kDefaultSafetyMargin,
          std::size_t max_handoffs        = 2);

        [[nodiscard]] std::size_t budget_tokens() const noexcept;
        [[nodiscard]] std::size_t available_tokens() const noexcept;
        [[nodiscard]] std::size_t handoff_max_bytes() const noexcept;

        // True when the chat history plus the next prompt exceeds the budget.
        [[nodiscard]] bool proactive_needed(ai::conversation const& chat, std::string_view next_prompt) const;

        [[nodiscard]] bool can_handoff() const noexcept {
            return m_handoffs < m_max_handoffs;
        }

        void note_handoff() noexcept {
            ++m_handoffs;
        }

      private:
        std::size_t m_context_tokens      = 0;
        std::size_t m_reserved_completion = kDefaultReservedCompletion;
        std::size_t m_safety_margin       = kDefaultSafetyMargin;
        std::size_t m_max_handoffs        = 2;
        std::size_t m_handoffs            = 0;
    };

} // namespace dana::agents
