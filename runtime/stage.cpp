#include "stage.hpp"

#include "./basic_context.hpp"
#include "invoke.hpp"
#include "tool_registry.hpp"
#include "tool_result.hpp"

#include <utility>

namespace dana {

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

    basic_context run_sub_tool(
      std::string_view                name,
      text::string_views              args,
      std::optional<std::string_view> stdin_text,
      facts const*                    extra_facts,
      bool                            inherit_file_scope) {
        return run_sub_tool_text(name, args, {}, stdin_text, extra_facts, inherit_file_scope);
    }

    basic_context run_sub_tool_text(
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
        if (!covers(context.granted(), desc->required)) {
            access const missing = desc->required & ~context.granted();
            throw tool_error{to_exit_code(tool_status::permission_denied),
                             "prompt: '" + std::string(name) + "' requires capability '" + to_string(desc->required) +
                               "' (missing capability: " + to_string(missing) + ")\n"};
        }

        facts prior = context.prior();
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
        environment env = context.env();

        invocation_options options;
        options.scope = context.scope();
        basic_context child(
          desc->name,
          args,
          std::move(prior),
          std::move(env),
          std::move(in),
          text,
          0,
          {},
          nullptr,
          std::nullopt,
          context.granted(),
          context.api_mode(),
          options);
        try {
            invoke_tool(*desc, child);
        } catch (tool_error const& err) {
            // The child's own stdin source is gone with the frame; report whether
            // it was spent so `auto` can mark the chain's pipe consumed.
            throw tool_error{err.exit_code(),
                             err.what(),
                             std::string{err.partial_output()},
                             err.no_clipboard(),
                             child.input().spent()};
        }
        return child;
    }

} // namespace dana
