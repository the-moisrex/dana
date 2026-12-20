#include "stage.hpp"

#include "invoke.hpp"
#include "tool_registry.hpp"
#include "tool_result.hpp"

#include <utility>

namespace dana {

    void result::write_stdout(std::string_view const chunk) {
        std::string filtered(chunk);
        if (output_filter) {
            output_filter(0, filtered);
        }
        if (filtered.empty()) {
            return;
        }
        out.append(filtered);
        if (stream.stream_stdout && stream.stdout_writer) {
            stream.stdout_writer(filtered);
            stdout_streamed = true;
        }
    }

    void result::write_stderr(std::string_view const chunk) {
        std::string filtered(chunk);
        if (output_filter) {
            output_filter(1, filtered);
        }
        if (filtered.empty()) {
            return;
        }
        stderr_buffer.append(filtered);
        if (stream.stream_stderr && stream.stderr_writer) {
            stream.stderr_writer(filtered);
            stderr_streamed = true;
        }
    }

    void result::finish_streams() const {
        if (stream.finish_stdout) {
            stream.finish_stdout();
        }
        if (stream.finish_stderr) {
            stream.finish_stderr();
        }
    }

    void stdin_source::load(std::string inp_content) {
        m_content = std::move(inp_content);
        m_piped   = true;
        m_spent   = false;
    }

    std::string clipboard_content(environment const& env) {
        return (env.clipboard_content != nullptr) ? env.clipboard_content() : std::string{};
    }

    std::optional<std::string> clipboard_identifier(environment const& env) {
        return (env.clipboard_identifier != nullptr) ? env.clipboard_identifier() : std::nullopt;
    }

    std::vector<std::filesystem::path> select_files(environment const& env) {
        return (env.select_files != nullptr) ? env.select_files() : std::vector<std::filesystem::path>{};
    }

    std::optional<std::filesystem::path> resolve_input_file(environment const& env, std::string_view wanted) {
        return (env.resolve_input_file != nullptr) ? env.resolve_input_file(wanted) : std::nullopt;
    }

    result run_sub_tool(
      view const&                     parent,
      std::string_view                name,
      text::string_views              args,
      std::optional<std::string_view> stdin_text,
      facts const*                    extra_facts,
      bool                            inherit_file_scope) {
        return run_sub_tool_text(parent, name, args, {}, stdin_text, extra_facts, inherit_file_scope);
    }

    result run_sub_tool_text(
      view const&                     parent,
      std::string_view                name,
      text::string_views              args,
      std::string_view                text,
      std::optional<std::string_view> stdin_text,
      facts const*                    extra_facts,
      bool                            inherit_file_scope) {
        auto const* desc = find_tool(name);
        if (desc == nullptr) {
            throw tool_error{3, "prompt: prompt '" + std::string(name) + "' not found\n"};
        }
        if (!covers(parent.granted, desc->required)) {
            access const missing = desc->required & ~parent.granted;
            throw tool_error{to_exit_code(tool_status::permission_denied),
                             "prompt: '" + std::string(name) + "' requires capability '" + to_string(desc->required) +
                               "' (missing capability: " + to_string(missing) + ")\n"};
        }

        facts prior = prior_of(parent);
        if (extra_facts != nullptr) {
            prior.merge(*extra_facts, true);
        }
        // A tool call reads what the model asked for, even if the chain already
        // embedded that file (which the `keys::files` dedup record would skip).
        if (!inherit_file_scope) {
            prior.erase(fact_keys::files);
        }

        stdin_source in;
        if (stdin_text) {
            in.load(std::string(*stdin_text));
        }

        result out;
        try {
            view const child{
              .name     = desc->name,
              .args     = args,
              .text     = text,
              .prior_   = &prior,
              .env_     = &env_of(parent),
              .in_      = &in,
              .granted  = parent.granted,
              .api_mode = parent.api_mode,
            };
            invoke_tool(*desc, child, out);
        } catch (tool_error const& err) {
            // The child's own stdin source is gone with the frame; report whether
            // it was spent so `auto` can mark the chain's pipe consumed.
            throw tool_error{err.exit_code(),
                             err.what(),
                             std::string{err.partial_output()},
                             err.no_clipboard(),
                             in.spent()};
        }
        return out;
    }

} // namespace dana
