#include "../core/process.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/permission.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_registry.hpp"

#include <array>
#include <chrono>
#include <format>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    static void render_help_cli(std::ostream& os);

    namespace {
        constexpr auto kCliTimeout = std::chrono::seconds{30};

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

    static node_task execute_cli(basic_context& ctx) {
        auto const               args = ctx.args();
        std::vector<std::string> cmd_args;
        for (std::size_t i = 0; i < args.size(); ++i) {
            // todo: replace with cosmetic version of this.
            if (args[i] == "--head") {
                ++i;
                continue;
            }
            if (is_number_flag(args[i]) || args[i] == kNoDedupFlag) {
                continue;
            }
            cmd_args.emplace_back(args[i]);
        }

        if (cmd_args.empty()) [[unlikely]] {
            auto const help_os = help_text(render_help_cli);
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
        ctx.set_folded(permission::shell_input_is_read_only(nlohmann::json{
          {"command", command},
        }));

        std::vector<std::string> const argv{"bash", "-c", "eval \"$0\" 2>&1", command};
        process::process_stream        stream(argv, std::string(ctx.input().text()), kCliTimeout);

        output_normalizer normalizer;
        while (auto chunk = stream.read_stdout()) {
            std::vector<std::string> parts;
            normalizer.feed(*chunk, [&](std::string_view text) {
                parts.emplace_back(text);
            });
            for (auto const& part : parts) {
                co_yield std::string_view(part);
            }
        }
        std::vector<std::string> tail;
        normalizer.finish([&](std::string_view text) {
            tail.emplace_back(text);
        });
        for (auto const& part : tail) {
            co_yield std::string_view(part);
        }

        auto const res = stream.wait();
        if (res.exit_code != 0) {
            if (!ctx.out().empty() && !ctx.out().ends_with('\n')) {
                co_yield std::string_view("\n");
            }
            std::string const message = std::format("(Exited with status: {})\n", res.exit_code);
            co_yield std::string_view(message);
        }
        co_await ctx.next();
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
      .render_help_fn    = &render_help_cli,
      .step_fn           = &execute_cli,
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
