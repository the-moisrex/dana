#include "basic_context.hpp"

#include "../ui/component.hpp"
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

    basic_context::basic_context(
      std::string_view const           name,
      text::string_views const         args,
      facts const&                     prior,
      environment const&               env,
      stdin_source&                    in,
      std::string_view const           text,
      std::size_t const                index,
      text::string_views const         body,
      chain_state* const               chain,
      std::optional<std::size_t> const head,
      access const                     granted,
      bool const                       api_mode,
      invocation_options const&        options)
      : m_name(name),
        m_text(text),
        m_index(index),
        m_body(body),
        m_prior(&prior),
        m_env(&env),
        m_in(&in),
        m_head(head),
        m_granted(granted),
        m_api_mode(api_mode),
        m_chain(chain),
        m_cursor(options.cursor),
        m_cancel(options.cancel),
        m_executor(options.exec),
        m_scope(options.scope) {
        auto parsed    = parse_presentation(args);
        m_presentation = parsed.options;
        if (!m_presentation.head_lines && options.head_lines) {
            m_presentation.head_lines = options.head_lines;
        }
        m_args = std::move(parsed.rest);
        {
            dynamic_scope const scope{*this};
            m_hooks = std::make_unique<invocation_hooks>();
        }
    }

    basic_context::basic_context(
      std::string_view const           name,
      text::string_views const         args,
      facts&&                          prior,
      environment&&                    env,
      stdin_source&&                   in,
      std::string_view const           text,
      std::size_t const                index,
      text::string_views const         body,
      chain_state* const               chain,
      std::optional<std::size_t> const head,
      access const                     granted,
      bool const                       api_mode,
      invocation_options const&        options)
      : m_name(name),
        m_text(text),
        m_index(index),
        m_body(body),
        m_owned_prior(std::move(prior)),
        m_owned_env(std::move(env)),
        m_owned_in(std::move(in)),
        m_head(head),
        m_granted(granted),
        m_api_mode(api_mode),
        m_chain(chain),
        m_cursor(options.cursor),
        m_cancel(options.cancel),
        m_executor(options.exec),
        m_scope(options.scope) {
        m_prior        = &*m_owned_prior;
        m_env          = &*m_owned_env;
        m_in           = &*m_owned_in;
        auto parsed    = parse_presentation(args);
        m_presentation = parsed.options;
        if (!m_presentation.head_lines && options.head_lines) {
            m_presentation.head_lines = options.head_lines;
        }
        m_args = std::move(parsed.rest);
        {
            dynamic_scope const scope{*this};
            m_hooks = std::make_unique<invocation_hooks>();
        }
    }

    basic_context::basic_context(basic_context const& source, access const granted, bool const api_mode)
      : m_name(source.m_name),
        m_text(source.m_text),
        m_index(source.m_index),
        m_body(source.m_body),
        m_prior(source.m_prior),
        m_env(source.m_env),
        m_in(source.m_in),
        m_head(source.m_head),
        m_granted(granted),
        m_api_mode(api_mode),
        m_chain(source.m_chain),
        m_cursor(source.m_cursor),
        m_cancel(source.m_cancel),
        m_executor(source.m_executor),
        m_scope(source.m_scope),
        m_presentation(source.m_presentation),
        m_args(source.m_args) {
        {
            dynamic_scope const scope{*this};
            m_hooks = std::make_unique<invocation_hooks>();
        }
    }

    basic_context basic_context::derive(access const granted, bool const api_mode) const {
        return {*this, granted, api_mode};
    }

    void basic_context::move_from(basic_context& other) noexcept {
        assert(&other != instance() && "cannot move a bound basic_context");
        assert(this != instance() && "cannot overwrite a bound basic_context");
        auto const prior_owned = other.m_owned_prior.has_value() && other.m_prior == &*other.m_owned_prior;
        auto const env_owned   = other.m_owned_env.has_value() && other.m_env == &*other.m_owned_env;
        auto const in_owned    = other.m_owned_in.has_value() && other.m_in == &*other.m_owned_in;

        m_name            = other.m_name;
        m_text            = other.m_text;
        m_index           = other.m_index;
        m_body            = other.m_body;
        m_owned_prior     = std::move(other.m_owned_prior);
        m_owned_env       = std::move(other.m_owned_env);
        m_owned_in        = std::move(other.m_owned_in);
        m_prior           = prior_owned ? &*m_owned_prior : other.m_prior;
        m_env             = env_owned ? &*m_owned_env : other.m_env;
        m_in              = in_owned ? &*m_owned_in : other.m_in;
        m_head            = other.m_head;
        m_granted         = other.m_granted;
        m_api_mode        = other.m_api_mode;
        m_out             = std::move(other.m_out);
        m_err             = std::move(other.m_err);
        m_stderr_buffer   = std::move(other.m_stderr_buffer);
        m_published       = std::move(other.m_published);
        m_no_clipboard    = other.m_no_clipboard;
        m_clear           = other.m_clear;
        m_restore         = std::move(other.m_restore);
        m_restore_append  = other.m_restore_append;
        m_silent          = other.m_silent;
        m_folded          = other.m_folded;
        m_stdout_streamed = other.m_stdout_streamed;
        m_stderr_streamed = other.m_stderr_streamed;
        m_stream          = std::move(other.m_stream);
        m_chain           = other.m_chain;
        m_cursor          = other.m_cursor;
        m_cancel          = std::move(other.m_cancel);
        m_executor        = other.m_executor;
        m_scope           = other.m_scope;
        m_presentation    = other.m_presentation;
        m_args            = std::move(other.m_args);
        m_hooks           = std::move(other.m_hooks);
    }

    basic_context::basic_context(basic_context&& other) noexcept {
        move_from(other);
    }

    basic_context& basic_context::operator=(basic_context&& other) noexcept {
        if (this != &other) {
            move_from(other);
        }
        return *this;
    }

    void basic_context::adopt_output(basic_context&& other) noexcept {
        m_out             = std::move(other.m_out);
        m_err             = std::move(other.m_err);
        m_stderr_buffer   = std::move(other.m_stderr_buffer);
        m_published       = std::move(other.m_published);
        m_no_clipboard    = other.m_no_clipboard;
        m_clear           = other.m_clear;
        m_restore         = std::move(other.m_restore);
        m_restore_append  = other.m_restore_append;
        m_silent          = other.m_silent;
        m_folded          = other.m_folded;
        m_stdout_streamed = other.m_stdout_streamed;
        m_stderr_streamed = other.m_stderr_streamed;
        m_stream          = std::move(other.m_stream);
    }

    void basic_context::emit(output_event const event) {
        std::visit(
          [this](auto const& typed) {
              emit(typed);
          },
          event);
    }

    void basic_context::emit_component(ui::emitted_component const& component) {
        bool const rich = m_scope != nullptr && m_scope->ui_sink != nullptr && component.dispatch;
        if (!(rich && component.ui_only) && component.text) {
            auto text = component.text();
            if (!text.empty()) {
                emit(out_event{text});
            }
        }
        if (rich) {
            component.dispatch(*m_scope->ui_sink);
        }
    }

    void basic_context::emit(out_event const event) {
        std::string chunk(event.text);
        {
            dynamic_scope const scope{*this};
            m_hooks->apply_output(output_stream::out, chunk);
        }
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
        {
            dynamic_scope const scope{*this};
            m_hooks->apply_output(output_stream::err, chunk);
        }
        if (!chunk.empty()) {
            m_stderr_buffer.append(chunk);
            if (m_stream.stream_stderr && m_stream.stderr_writer) {
                m_stream.stderr_writer(chunk);
                m_stderr_streamed = true;
            }
        }
    }

    void basic_context::apply_output_filter(output_stream const stream, std::string& chunk) {
        dynamic_scope const scope{*this};
        m_hooks->apply_output(stream, chunk);
    }

    void basic_context::emit(std::string_view const chunk) {
        emit(out_event{chunk});
    }

    void basic_context::write_stdout(std::string_view const chunk) {
        emit(out_event{chunk});
    }

    void basic_context::write_stderr(std::string_view const chunk) {
        emit(err_event{chunk});
    }

    void basic_context::finish_streams() const {
        if (m_stream.finish_stdout) {
            m_stream.finish_stdout();
        }
        if (m_stream.finish_stderr) {
            m_stream.finish_stderr();
        }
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
