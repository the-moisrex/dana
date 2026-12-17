#pragma once

// Streaming renderer for the normalised events.  On a terminal the answer is
// rendered as Markdown while it streams and reasoning is dimmed on stderr; when
// piped (or with --raw) the visible text is written untouched so
// `ai.grok … > answer.md` stays clean.  The chain context always receives the
// plain answer, never the styled bytes.

#include "events.hpp"

#include <functional>
#include <string>
#include <string_view>

namespace dana::ai {

    struct render_options {
        bool show_thinking = true;
        bool raw           = false;
        bool color         = true;
        bool debug         = false;
        bool force_tty     = false;
        int  width         = 0;
        int  height        = 0;
    };

    struct [[nodiscard]] renderer {
        using writer = std::function<void(std::string_view)>;

        explicit renderer(render_options const& options);
        renderer(render_options const& options, writer out, writer err);

        void handle(stream_event const& event);
        void write_debug(stream_event const& event);

        // Flush the pending line and report token usage; returns the error text
        // (empty when the turn succeeded).
        std::string finish();

        [[nodiscard]] std::string_view text() const noexcept {
            return m_text;
        }

        [[nodiscard]] std::string_view thinking() const noexcept {
            return m_thinking;
        }

        [[nodiscard]] std::string_view error() const noexcept {
            return m_error;
        }

        // Forget an error from a failed attempt that was retried successfully.
        void clear_error() {
            m_error.clear();
        }

      private:
        void        emit_text(std::string_view chunk);
        void        emit_thinking(std::string_view chunk);
        void        emit_tool(stream_event const& event);
        void        write_out(std::string_view chunk);
        void        write_err(std::string_view chunk);
        void        flush_line();
        std::string style_line(std::string_view line);

        render_options m_options;
        writer         m_out;
        writer         m_err;
        std::string    m_text;
        std::string    m_thinking;
        std::string    m_tool_notes;
        std::string    m_usage;
        std::string    m_error;
        std::string    m_line_buffer;
        bool           m_in_code_fence      = false;
        bool           m_tty                = false;
        bool           m_err_tty            = false;
        bool           m_emitted_thinking   = false;
        bool           m_thinking_line_open = false;
        bool           m_thinking_dim_open  = false;
        bool           m_emitted_tool       = false;
        bool           m_started_answer     = false;
    };

} // namespace dana::ai
