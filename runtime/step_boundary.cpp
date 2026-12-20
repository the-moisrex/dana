#include "step_boundary.hpp"

#include "../core/sanitize.hpp"
#include "../core/strings.hpp"

#include <string>
#include <utility>

namespace dana {

    std::string join_blocks(std::string_view prefix, std::string_view body) {
        while (!prefix.empty() && prefix.back() == '\n') {
            prefix.remove_suffix(1);
        }
        while (!body.empty() && body.back() == '\n') {
            body.remove_suffix(1);
        }
        if (prefix.empty()) {
            return std::string(body);
        }
        if (body.empty()) {
            return std::string(prefix);
        }
        std::string out(prefix);
        out += "\n\n";
        out.append(body);
        return out;
    }

    bool outcome_has_output(segment_outcome const& outcome) {
        return !text::strip_newlines(outcome.out).empty();
    }

    std::string step_boundary::materialize_input(step_input& input) {
        std::string text = m_state->text;
        // A sink that ignores its input (`.stashed`) leaves a pending pipe for
        // a later sink instead of folding it into the context it replaces.
        if (*m_stdin_pending && !input.keeps_stdin) {
            std::string with_stdin = join_blocks(input.stdin_text, text);
            // A silent sink is a passthrough tap: it must not spend the pipe.
            // Keep the stdin in the accumulated context so a later sink still
            // receives it (the sink sees its own --head/legend-trimmed copy).
            if (!input.stream_output) {
                m_state->text = with_stdin;
            }
            text             = std::move(with_stdin);
            *m_stdin_pending = false;
        }
        if (m_state->redacted && !text.empty() && !input.inner_process) {
            std::string with_legend  = std::string(sanitize::kRedactionLegend);
            with_legend             += "\n\n";
            with_legend             += text;
            text                     = std::move(with_legend);
        }
        return text;
    }

    step_update step_boundary::apply(
      segment_outcome const& outcome,
      sink_options const&    options,
      bool const             append_context) {
        step_update result;
        bool const  has_output = outcome_has_output(outcome);
        if (outcome.failed) {
            result.merge = "abort";
            if (options.failure == sink_failure::abort) {
                result.abort = true;
                return result;
            }
            result.merge = "skip";
            if (options.failure == sink_failure::skip) {
                return result;
            }
            if (has_output) {
                if (append_context) {
                    result.merge = "append";
                    append(*m_state, outcome.out, outcome.redacted);
                } else {
                    result.merge = "replace";
                    m_state->text = std::string(text::strip_newlines(outcome.out));
                    if (!m_state->text.empty()) {
                        m_state->text += '\n';
                    }
                    m_state->redacted = outcome.redacted;
                }
            } else {
                result.merge = "skip";
            }
            m_state->incomplete = true;
            return result;
        }
        // `.stashed` restores a whole chain snapshot: text, facts, redaction
        // flag and failure taint. It replaces the context (or appends to it,
        // when the prompt already built the merged snapshot) without deriving
        // anything from the sink's own output.
        if (outcome.restore) {
            *m_state      = *outcome.restore;
            result.merge = outcome.restore_append ? "append" : "replace";
            return result;
        }
        // A sink can ask for a fresh context (`.clear`, and `.flush` once its
        // file is written): drop everything a later section would inherit — the
        // accumulated text and facts, redaction flag and failure taint. Already
        // emitted output, the clipboard and the exit status are unaffected.
        if (outcome.clear) {
            result.merge = "clear";
            clear(*m_state);
            return result;
        }
        m_state->known.merge(outcome.published, true);
        // A silent sink (`.save`) is a tap: it observes the context without
        // producing an answer. Keep both the context and any existing failure
        // taint so later sinks still apply their own --on-error policy.
        if (!has_output) {
            result.merge = "passthrough";
            return result;
        }
        result.merge = append_context ? "append" : "replace";
        if (append_context) {
            append(*m_state, outcome.out, outcome.redacted);
        } else {
            m_state->text = std::string(text::strip_newlines(outcome.out));
            if (!m_state->text.empty()) {
                m_state->text += '\n';
            }
            m_state->redacted = outcome.redacted;
        }
        m_state->incomplete = false;
        return result;
    }

} // namespace dana
