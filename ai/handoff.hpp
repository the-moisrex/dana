#pragma once

// Deterministic `.handoff` document rendering: a bounded transcript of a saved
// conversation plus the next instruction. Kept separate from the tool wrapper
// so the rendering, dedupe and bounding rules are unit-testable.

#include "conversation_store.hpp"

#include <cstddef>
#include <string>
#include <string_view>

namespace dana::ai::handoff {

    inline constexpr std::size_t kDefaultMaxBytes = std::size_t{24} * 1024;

    inline constexpr std::string_view kDefaultNextStep = "Continue from where the previous conversation stopped.";

    // Strip the previous assistant answer from the chain text using the same
    // rule as `.ai.reply`: when the text begins with the answer (ignoring
    // trailing newlines and leading whitespace), only the newly appended
    // instruction remains.
    [[nodiscard]] std::string trailing_instruction(std::string_view chain_text, std::string_view previous_answer);

    // Render a bounded handoff document. Whole turns are kept from the head
    // (the original task) and the tail (recent work), with an omission marker
    // between them; the result never exceeds `max_bytes`.
    [[nodiscard]] std::string render(
      conversation_store::conversation const& source,
      std::string_view                        next_step,
      std::size_t                             max_bytes = kDefaultMaxBytes);

} // namespace dana::ai::handoff
