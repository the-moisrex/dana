#include "../core/process.hpp"
#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/permission.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_registry.hpp"

#include <array>
#include <chrono>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    static void render_help_cli(std::ostream& os);

    namespace {
        constexpr auto kCliTimeout = std::chrono::seconds{30};

        // Stream at most the first `limit` lines; `--head 0` keeps one line, the
        // same range rule trim_context_nl applies to the captured output.
        class head_limiter {
          public:
            explicit head_limiter(std::optional<std::size_t> head) {
                if (head) {
                    m_limit = *head == 0 ? std::size_t{1} : *head;
                }
            }

            template <typename Emit>
            void feed(std::string_view chunk, Emit const& emit) {
                if (!m_limit) {
                    emit(chunk);
                    return;
                }
                if (m_done) {
                    return;
                }
                std::size_t pos = 0;
                while (pos < chunk.size() && m_lines < *m_limit) {
                    auto const newline_pos = chunk.find('\n', pos);
                    if (newline_pos == std::string_view::npos) {
                        emit(chunk.substr(pos));
                        return;
                    }
                    emit(chunk.substr(pos, newline_pos - pos + 1));
                    pos = newline_pos + 1;
                    ++m_lines;
                    if (m_lines == *m_limit) {
                        m_done = true;
                        return;
                    }
                }
            }

          private:
            std::optional<std::size_t> m_limit;
            std::size_t                m_lines = 0;
            bool                       m_done  = false;
        };

        // Streaming equivalent of trim_context_nl: hold trailing newlines until
        // more content proves they are interior, then end with exactly one.
        class output_normalizer {
          public:
            template <typename Emit>
            void feed(std::string_view chunk, Emit const& emit) {
                if (chunk.empty()) {
                    return;
                }
                m_seen          = true;
                std::size_t pos = 0;
                while (pos < chunk.size()) {
                    if (chunk.at(pos) == '\n') {
                        m_pending_newlines += '\n';
                        ++pos;
                        continue;
                    }
                    if (!m_pending_newlines.empty()) {
                        emit(m_pending_newlines);
                        m_pending_newlines.clear();
                    }
                    std::size_t end = pos;
                    while (end < chunk.size() && chunk.at(end) != '\n') {
                        ++end;
                    }
                    emit(chunk.substr(pos, end - pos));
                    pos = end;
                }
            }

            template <typename Emit>
            void finish(Emit const& emit) {
                if (!m_seen) {
                    return;
                }
                while (!m_pending_newlines.empty() && m_pending_newlines.back() == '\n') {
                    m_pending_newlines.pop_back();
                }
                if (!m_pending_newlines.empty()) {
                    emit(m_pending_newlines);
                    m_pending_newlines.clear();
                }
                emit("\n");
            }

          private:
            std::string m_pending_newlines;
            bool        m_seen = false;
        };
    } // namespace

    static void execute_cli(view const& v, result& r) {
        auto head_lines = head_lines_or_throw(v);

        auto cmd_args = positional_args(v);

        if (cmd_args.empty()) {
            std::string help_os = help_text(render_help_cli);
            throw soft_error{"prompt cli: no command provided\n" + help_os};
        }

        // cli.sh: cmd_description="${ARGS[*]}" and eval "${ARGS[@]}" 2>&1 — eval
        // joins its arguments with spaces, so a single joined string is faithful.
        std::string command;
        for (std::size_t i = 0; i < cmd_args.size(); ++i) {
            if (i != 0U) {
                command += ' ';
            }
            command += cmd_args[i];
        }

        // Only read-only commands fold their output in the TUI; a build or test
        // run stays expanded so its progress is visible.
        r.folded = permission::shell_input_is_read_only(nlohmann::json{
          {"command", command},
        });

        // `process::command` takes string views, so the argv must not be a
        // null-terminated `char const*` vector: the trailing nullptr would be
        // turned into a `string_view` (and crash in strlen).
        std::array<std::string_view, 4> const argv{"bash", "-c", "eval \"$0\" 2>&1", command};
        process::command                      cmd{argv};
        cmd.stdin_data(std::string(in_of(v).text()));
        cmd.timeout(kCliTimeout);

        head_limiter      limiter{head_lines};
        output_normalizer normalizer;
        cmd.on_stdout([&](std::string_view chunk) {
            limiter.feed(chunk, [&](std::string_view part) {
                normalizer.feed(part, [&](std::string_view text) {
                    r.write_stdout(text);
                });
            });
        });
        auto const res = cmd.run();
        normalizer.finish([&](std::string_view text) {
            r.write_stdout(text);
        });

        if (res.exit_code != 0) {
            if (!r.out.empty() && !r.out.ends_with('\n')) {
                r.write_stdout("\n");
            }
            r.write_stdout(std::format("(Exited with status: {})\n", res.exit_code));
        }
    }

    static void render_help_cli(std::ostream& os) {
        os << R"EOF(Usage: prompt cli [--head N] <command> [args...]
       some-input | prompt cli [--head N] <command> [args...]

Executes the given CLI command and appends its output.
Useful for appending the output of arbitrary commands to your prompt chain.

Options:
  --head N   Keep only the first N lines of the command output
)EOF";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    // The tool declaration: a descriptor keeps a pointer to it, so it is a static.

    namespace {
        access cli_required_for_call(tool_call::call const& call) {
            return permission::shell_input_is_read_only(call.input) ? access::none : access::write;
        }

        std::string cli_guidance(catalog_context const& /*ctx*/) {
            return "- Prefer dedicated tools over shell commands; fall back to the shell when a tool\n"
                   "  cannot do what you need. Do not chain commands with separators like\n"
                   "  `echo \"====\";` or `printf '---'`; the output becomes noisy.\n";
        }
    } // namespace

    // NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
    DANA_TOOL({
      .name              = "cli",
      .summary           = "Executes the given CLI command and appends its output. Useful for "
                           "appending the output of arbitrary commands to your prompt chain.",
      .execute_fn        = &execute_cli,
      .render_help_fn    = &render_help_cli,
      .permission_action = "shell",
      .input             = schema::make_input(
        {
          schema::int_flag("head", "Keep only the first N lines of the command output"),
          schema::bool_flag("background", "Start the command in the background and return a shellID"),
          schema::str_flag("workdir", "Working directory for a background command"),
        },
        {
          schema::argument("COMMAND", "Command and arguments to run", true, true),
        }),
      .guidance_fn          = &cli_guidance,
      .category             = dana::tool_category::core,
      .required_for_call_fn = &cli_required_for_call,
      .required             = access::executable,
    });

} // namespace dana
