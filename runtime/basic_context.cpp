#include "basic_context.hpp"
#include "tool_registry.hpp"

#include <charconv>
#include <limits>
#include <string>
#include <utility>

namespace dana {

    namespace {

        bool parse_head_value(std::string_view const value, std::size_t& out) {
            if (value.empty()) {
                return false;
            }
            std::size_t parsed = 0;
            auto const* begin  = value.data();
            auto const* end    = value.data() + value.size();
            auto [ptr, ec]     = std::from_chars(begin, end, parsed);
            if (ec != std::errc{} || ptr != end) {
                return false;
            }
            out = parsed;
            return true;
        }

        struct parsed_presentation {
            presentation_options          options;
            std::vector<std::string_view> rest;
        };

        // Parse the dispatcher-owned cosmetic flags for middleware nodes. `--`
        // ends option parsing and is preserved in `rest` (legacy tools treated it
        // as an ordinary argument).
        parsed_presentation parse_presentation(text::string_views const args) {
            parsed_presentation parsed;
            bool                positional = false;
            for (std::size_t i = 0; i < args.size(); ++i) {
                std::string_view const arg = args[i];
                if (positional) {
                    parsed.rest.push_back(arg);
                    continue;
                }
                if (arg == "--") {
                    positional = true;
                    parsed.rest.push_back(arg);
                    continue;
                }
                if (arg == "--head" || arg.starts_with("--head=")) {
                    std::string_view value;
                    if (arg == "--head") {
                        if (i + 1 >= args.size()) {
                            throw usage_error{"Missing value for --head\n"};
                        }
                        value = args[++i];
                    } else {
                        value = arg.substr(std::string_view("--head=").size());
                    }
                    std::size_t head = 0;
                    if (!parse_head_value(value, head)) {
                        throw usage_error{"--head requires a non-negative integer\n"};
                    }
                    parsed.options.head_lines = head;
                    continue;
                }
                parsed.rest.push_back(arg);
            }
            return parsed;
        }

    } // namespace

    basic_context::basic_context(view const& input, invocation_options const options)
      : m_name(input.name),
        m_text(input.text),
        m_index(input.index),
        m_body(input.body),
        m_prior(input.prior_),
        m_env(input.env_),
        m_in(input.in_),
        m_view_chain(input.chain),
        m_head(input.head),
        m_granted(input.granted),
        m_api_mode(input.api_mode),
        m_chain(options.chain),
        m_cursor(options.cursor),
        m_cancel(std::move(options.cancel)),
        m_executor(options.exec) {
        auto parsed    = parse_presentation(input.args);
        m_presentation = parsed.options;
        if (!m_presentation.head_lines && options.head_lines) {
            m_presentation.head_lines = options.head_lines;
        }
        m_args  = std::move(parsed.rest);
        m_hooks = std::make_unique<invocation_hooks>(*this);
    }

    void basic_context::adopt_result(result&& legacy) {
        m_out             = std::move(legacy.out);
        m_err             = std::move(legacy.err);
        m_stderr_buffer   = std::move(legacy.stderr_buffer);
        m_published       = std::move(legacy.published);
        m_no_clipboard    = legacy.no_clipboard;
        m_clear           = legacy.clear;
        m_restore         = std::move(legacy.restore);
        m_restore_append  = legacy.restore_append;
        m_silent          = legacy.silent;
        m_folded          = legacy.folded;
        m_stdout_streamed = legacy.stdout_streamed;
        m_stderr_streamed = legacy.stderr_streamed;
        m_stream          = std::move(legacy.stream);
    }

    result basic_context::release_result() {
        result legacy;
        legacy.out             = std::move(m_out);
        legacy.err             = std::move(m_err);
        legacy.stderr_buffer   = std::move(m_stderr_buffer);
        legacy.published       = std::move(m_published);
        legacy.no_clipboard    = m_no_clipboard;
        legacy.clear           = m_clear;
        legacy.restore         = std::move(m_restore);
        legacy.restore_append  = m_restore_append;
        legacy.silent          = m_silent;
        legacy.folded          = m_folded;
        legacy.stdout_streamed = m_stdout_streamed;
        legacy.stderr_streamed = m_stderr_streamed;
        legacy.stream          = std::move(m_stream);
        return legacy;
    }

    void basic_context::emit(output_event const event) {
        std::visit(
          [this](auto const& typed) {
              emit(typed);
          },
          event);
    }

    void basic_context::emit(out_event const event) {
        std::string chunk(event.text);
        m_hooks->apply_output(output_stream::out, chunk);
        if (!chunk.empty()) {
            // Write without re-entering the result filter: this chunk already
            // passed through the pipeline above.
            m_out.append(chunk);
            if (m_stream.stream_stdout && m_stream.stdout_writer) {
                m_stream.stdout_writer(chunk);
                m_stdout_streamed = true;
            }
        }
    }

    void basic_context::emit(err_event const event) {
        std::string chunk(event.text);
        m_hooks->apply_output(output_stream::err, chunk);
        if (!chunk.empty()) {
            m_stderr_buffer.append(chunk);
            if (m_stream.stream_stderr && m_stream.stderr_writer) {
                m_stream.stderr_writer(chunk);
                m_stderr_streamed = true;
            }
        }
    }

    void basic_context::apply_output_filter(output_stream const stream, std::string& chunk) {
        m_hooks->apply_output(stream, chunk);
    }

    void basic_context::emit(std::string_view const chunk) {
        emit(out_event{chunk});
    }

    void basic_context::clear() {
        if (m_chain != nullptr) {
            dana::clear(*m_chain);
        }
        // Legacy dispatcher marker: the actual clear already happened above; the
        // flag keeps the history merge label (`clear`) and update_from_sink's
        // idempotent clear path during transition.
        m_clear = true;
    }

    void basic_context::replace_context(std::string_view const text) {
        if (m_chain == nullptr) {
            return;
        }
        m_chain->text = std::string(text::strip_newlines(text));
        if (!m_chain->text.empty()) {
            m_chain->text += '\n';
        }
        m_chain->redacted   = false;
        m_chain->incomplete = false;
    }

    void basic_context::append_context(std::string_view const text, bool const redacted) {
        if (m_chain != nullptr) {
            dana::append(*m_chain, text, redacted);
        }
    }

    void basic_context::restore(chain_state const& snapshot) {
        if (m_chain != nullptr) {
            *m_chain = snapshot;
        }
    }

    void basic_context::suppress_output() {
        m_silent = true;
    }

    tool_descriptor const* basic_context::previous_tool() const noexcept {
        if (m_cursor == nullptr) {
            return nullptr;
        }
        if (!m_cursor->body_plan.empty()) {
            if (m_cursor->body_index == 0 || m_cursor->body_index > m_cursor->body_plan.size()) {
                return nullptr;
            }
            if (m_cursor->body_index - 1 < m_cursor->body_descs.size()) {
                return m_cursor->body_descs[m_cursor->body_index - 1];
            }
            return find_tool(m_cursor->body_plan[m_cursor->body_index - 1].name);
        }
        auto const& plan  = m_cursor->plan;
        auto const  index = m_index;
        if (plan.empty() || index == 0) {
            return nullptr;
        }
        std::size_t const previous = index - 1;
        if (previous >= plan.size()) {
            return nullptr;
        }
        return plan[previous];
    }

    tool_descriptor const* basic_context::next_tool() const noexcept {
        if (m_cursor == nullptr) {
            return nullptr;
        }
        if (!m_cursor->body_plan.empty()) {
            std::size_t const next = m_cursor->body_index + 1;
            if (next >= m_cursor->body_plan.size() || next >= m_cursor->body_end) {
                return nullptr;
            }
            if (next < m_cursor->body_descs.size()) {
                return m_cursor->body_descs[next];
            }
            return find_tool(m_cursor->body_plan[next].name);
        }
        auto const& plan  = m_cursor->plan;
        auto const  index = m_index;
        if (plan.empty()) {
            return nullptr;
        }
        std::size_t const next = index + 1;
        if (next >= plan.size()) {
            return nullptr;
        }
        return plan[next];
    }

    bool basic_context::at_end() const noexcept {
        return m_cursor == nullptr || m_cursor->index >= m_cursor->end;
    }

    bool basic_context::at_body_end() const noexcept {
        return m_cursor == nullptr || m_cursor->body_plan.empty() || m_cursor->body_index >= m_cursor->body_end ||
               m_cursor->body_index >= m_cursor->body_plan.size();
    }

    std::span<prompt_invocation const> basic_context::body_plan() const noexcept {
        if (m_cursor == nullptr) {
            return {};
        }
        return m_cursor->body_plan;
    }

} // namespace dana
