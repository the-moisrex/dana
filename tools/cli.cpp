#include "../core/process.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/catalog_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/permission.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <array>
#include <chrono>
#include <format>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    constexpr std::string_view help_cli = R"HELP(Usage: prompt cli [--head N] <command> [args...]
       some-input | prompt cli [--head N] <command> [args...]

Executes the given CLI command and appends its output.
Useful for appending the output of arbitrary commands to your prompt chain.

Options:
  --head N   Keep only the first N lines of the command output
)HELP";

    namespace {
        constexpr auto kCliTimeout = std::chrono::seconds{30};
    } // namespace

    static node_task execute_cli() {
        auto const               args = context.args();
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
            auto const help_os = std::string(help_cli);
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
        context.set_folded(permission::shell_input_is_read_only(nlohmann::json{
          {"command", command},
        }));
        // Report the fold state before the first output chunk so a streaming
        // client tags every chunk with the final value (the dispatcher's
        // post-segment report arrives after the output).
        if (chain_scope const* const scope = context.scope()) {
            scope->emit_progress(output_folded_event{context.folded()});
        }

        std::vector<std::string> const argv{"bash", "-c", "eval \"$0\" 2>&1", command};
        chain_scope const* const       scope         = context.scope();
        cancel_token const             token         = context.cancellation();
        auto const                     should_cancel = [scope, token] {
            return token.cancelled() || (scope != nullptr && scope->is_cancelled());
        };
        process::process_stream stream(
          argv,
          std::string(context.input().text()),
          kCliTimeout,
          process::stderr_mode::to_stdout,
          should_cancel);

        // Stream the raw chunks as they arrive. Normalizing trailing newlines
        // here would hold each line's terminator until the next line starts,
        // stalling the live writer (which flushes per newline). The captured
        // result is normalized once the command finishes instead.
        while (auto chunk = stream.read_stdout()) {
            co_yield std::move(*chunk);
        }
        if (stream.cancelled()) {
            (void) stream.wait();
            throw cancelled_error{};
        }

        auto const res = stream.wait();
        if (!context.out().empty()) {
            context.set_output(trim_context_nl(context.out(), std::nullopt));
        }
        if (res.exit_code != 0) {
            if (!context.out().empty() && !context.out().ends_with('\n')) {
                co_yield std::string_view("\n");
            }
            std::string const message = std::format("(Exited with status: {})\n", res.exit_code);
            co_yield std::string_view(message);
        }
        co_await context.next();
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    // The tool declaration: a descriptor keeps a pointer to it, so it is a static.

    namespace {
        access cli_required_for_call(tool_call::call const& call) {
            return permission::shell_input_is_read_only(call.input) ? access::none : access::write;
        }

        std::string cli_guidance(catalog_context const& ctx) {
            std::string out =
              "- Prefer dedicated tools over shell commands; fall back to the shell when a tool\n"
              "  cannot do what you need. Do not chain commands with separators like\n"
              "  `echo \"====\";` or `printf '---'`; the output becomes noisy.\n";
            if (ctx.cli_description) {
                out +=
                  "- When calling `cli`, include `_description` with one short sentence\n"
                  "  describing what the command is doing; it is shown to the user.\n";
            }
            return out;
        }
    } // namespace

    std::string cli_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args, {"--head", "--workdir"});
        if (!operand.empty()) {
            return "Run " + std::string(operand);
        }
        return "Run command";
    }

    // NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
    DANA_TOOL({
      .name              = "cli",
      .summary           = "Executes the given CLI command and appends its output. Useful for "
                           "appending the output of arbitrary commands to your prompt chain.",
      .render_help_fn    = help_cli | dana::as_help,
      .step_fn           = &execute_cli,
      .title_fn          = &cli_title,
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
