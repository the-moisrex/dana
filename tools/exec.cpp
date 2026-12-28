#include "../core/env.hpp"
#include "../core/process.hpp"
#include "../extract/render.hpp"
#include "../runtime/agent.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/chain_runner.hpp"
#include "../runtime/chain_scope.hpp"
#include "../runtime/chaining.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/extract.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/policy.hpp"
#include "../runtime/sink.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_registry.hpp"

#include <cctype>
#include <chrono>
#include <cstdint>
#include <format>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    static std::string render_help_exec();

    namespace {

        // The text a selector takes out of the chain context, rendered exactly as
        // `md.extract --select` would (a command is its command line).
        [[nodiscard]] std::string extract_text(extract::selection const& sel) {
            auto const matches = extract::run(context.text(), sel);
            return extract::render_selection(matches, sel, false, {});
        }

        [[nodiscard]] std::vector<std::string> command_lines(std::string_view text) {
            std::vector<std::string> lines;
            std::size_t              begin = 0;
            while (begin <= text.size()) {
                auto const       end = text.find('\n', begin);
                std::string_view line(text.data() + begin, (end == std::string::npos ? text.size() : end) - begin);
                while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
                    line.remove_prefix(1);
                }
                while (!line.empty() && (line.back() == ' ' || line.back() == '\t' || line.back() == '\r')) {
                    line.remove_suffix(1);
                }
                if (!line.empty() && line.front() != '#') {
                    lines.emplace_back(line);
                }
                if (end == std::string::npos) {
                    break;
                }
                begin = end + 1;
            }
            return lines;
        }

        [[nodiscard]] bool is_prompt_command(std::string_view program) {
            if (program == "prompt") {
                return true;
            }
            return program == agent::program_name(context.env().exe_path.string());
        }

        // `.extract .exec` leaves the context as exactly the selected command. Running
        // that directly keeps the two-stage flow, while a multi-line AI answer still
        // goes through the extractor. Only a `prompt` command is recognised this way:
        // one line of prose must never become one.
        [[nodiscard]] std::optional<std::string> direct_prompt_command(std::string_view text) {
            while (!text.empty() && std::isspace(static_cast<std::uint8_t>(text.front())) != 0) {
                text.remove_prefix(1);
            }
            while (!text.empty() && std::isspace(static_cast<std::uint8_t>(text.back())) != 0) {
                text.remove_suffix(1);
            }
            if (text.empty()) {
                return std::nullopt;
            }
            auto const             newline = text.find('\n');
            std::string_view const first   = newline == std::string_view::npos ? text : text.substr(0, newline);
            if (newline != std::string_view::npos) {
                std::string_view rest = text.substr(newline + 1);
                while (!rest.empty() && std::isspace(static_cast<std::uint8_t>(rest.front())) != 0) {
                    rest.remove_prefix(1);
                }
                if (!rest.empty()) {
                    return std::nullopt;
                }
            }
            std::string const exe = agent::program_name(context.env().exe_path.string());
            bool const        prompt_line =
              first == "prompt" || first.starts_with("prompt ") || first == exe || first.starts_with(exe + " ");
            if (!prompt_line) {
                return std::nullopt;
            }
            return std::string(first);
        }

        void validate_chain(text::string_views tokens) {
            if (tokens.empty()) {
                throw usage_error{"prompt exec: the `prompt` command has no prompts\n"};
            }
            std::vector<std::string_view> argv;
            argv.reserve(tokens.size() + 1);
            argv.emplace_back("prompt");
            for (auto const token : tokens) {
                argv.emplace_back(token);
            }
            auto const chain = parse_chain(argv, all_tools());
            if (!chain.error.empty()) {
                throw usage_error{chain.error + "\n"};
            }
        }

        void append_command_output(std::string& out, std::string_view text) {
            if (text.empty()) {
                return;
            }
            if (!out.empty()) {
                out += '\n';
            }
            out += text;
        }

    } // namespace

    static node_task execute_exec() {
        auto spec = agent::parse_exec_args(context.args());

        policy::engine policy_engine(context.env());
        if (chain_scope const* const scope = context.scope()) {
            policy_engine.add_grants(scope->grants);
            policy_engine.set_yes(spec.yes || scope->yes);
            policy_engine.set_ask(scope->permission_ask);
        } else {
            policy_engine.set_yes(spec.yes);
        }

        std::optional<std::string> const direct =
          spec.selector.empty() ? direct_prompt_command(context.text()) : std::nullopt;

        std::vector<std::vector<std::string>> commands;
        if (!spec.command.empty()) {
            // A single token containing whitespace is a command line (`prompt
            // .exec 'git status'`); several tokens are already argv and are used
            // verbatim, so an argument may contain spaces or shell metacharacters.
            if (spec.command.size() == 1 && spec.command.front().find_first_of(" \t\n") != std::string::npos) {
                commands.push_back(agent::split_command(spec.command.front()));
            } else {
                commands.push_back(spec.command);
            }
        } else if (direct.has_value()) {
            commands.push_back(agent::split_command(*direct));
        } else {
            std::optional<extract::selection> sel;
            if (!spec.selector.empty()) {
                sel = extract::parse_selection(spec.selector);
            } else if (auto expected = context.prior().get(fact_keys::expect)) {
                sel = extract::primary(*expected);
            }
            if (!sel.has_value()) {
                sel = extract::parse_selection("auto");
            }
            if (context.text().empty()) {
                throw soft_error{"prompt exec: no accumulated context to extract a command from\n"};
            }
            for (auto const& line : command_lines(extract_text(*sel))) {
                commands.push_back(agent::split_command(line));
            }
            if (commands.empty()) {
                throw soft_error{"prompt exec: no command in the extracted context\n"};
            }
        }

        // `prompt` alone means the outer chain parser split the intended child
        // chain (`prompt .exec prompt .note hi`): point at the `--` escape.
        if (commands.size() == 1 && commands.front().size() == 1 && is_prompt_command(commands.front().front())) {
            throw usage_error{
              "prompt exec: put `--` before a `prompt` command so its prompts stay its own:\n"
              "  prompt ... .exec -- prompt .tse foolad .tse.analyze\n"};
        }

        if (spec.print_only) {
            std::string output;
            for (auto const& argv : commands) {
                output += agent::join_argv(argv);
                output += '\n';
            }
            co_yield output;
            co_return;
        }

        std::string output;
        for (auto argv : commands) {
            if (argv.empty()) {
                continue;
            }

            if (is_prompt_command(argv.front())) {
                std::vector<std::string> tokens(argv.begin() + 1, argv.end());
                validate_chain(tokens);
                policy_engine.require_chain(tokens);

                chain_scope child;
                if (chain_scope const* const parent = context.scope()) {
                    child = parent->child();
                } else {
                    child.inner = true;
                    child.depth = 1;
                }
                chain_request request;
                request.program   = argv.front() == "prompt" ? "prompt" : context.env().exe_path.string();
                request.tokens    = std::move(tokens);
                request.has_stdin = spec.stdin_data;
                if (spec.stdin_data) {
                    request.stdin_text = std::string(context.text());
                }
                request.scope = &child;
                std::string child_out;
                std::string child_err;
                request.output.write_stdout = [&child_out](std::string_view chunk) {
                    child_out.append(chunk);
                };
                request.output.write_stderr = [&child_err](std::string_view chunk) {
                    child_err.append(chunk);
                };
                request.output.copy_clipboard = [](std::string_view) {};
                auto const result             = run_chain(std::move(request));
                if (result.exit_code != 0) {
                    throw tool_error{result.exit_code, child_err, output};
                }
                context.diagnostic_buffer() += child_err;
                append_command_output(output, child_out);
                continue;
            }

            policy_engine.require(argv);

            process::command command{argv};
            command.timeout(spec.timeout).capture_stderr();
            if (spec.stdin_data) {
                command.stdin_data(std::string(context.text()));
            }

            auto const result = command.run();
            if (result.timed_out) {
                throw tool_error{
                  1,
                  std::format("prompt exec: timed out after {}s: {}\n", spec.timeout.count(), agent::join_argv(argv)),
                  output};
            }
            if (result.exit_code != 0) {
                throw tool_error{result.exit_code, result.stderr_data, output};
            }
            context.diagnostic_buffer() += result.stderr_data;
            append_command_output(output, result.stdout_data);
        }
        co_yield output;
    }

    static std::string render_help_exec() {
        std::string out;
        out += R"EOF(Usage: prompt <prompts...> .exec [SELECTOR] [--stdin] [--print] [--yes] [--timeout SEC]
       prompt <prompts...> .exec [--] COMMAND [ARG...]

Run one command and replace the chain context with its output. With no command
arguments the command is extracted from the context with `bin/md.extract`
(selector -> the shape `.expect`/`.delegate` published -> auto). A command that
starts with `prompt` runs a child prompt chain, so an AI-generated delegate
command executes with the chain's normal semantics.

No shell is involved: an extracted command line is split with quotes and
backslashes only; program arguments given directly are used verbatim. Pipes,
redirections, `&&`, substitutions and globs in a command line are refused.
Commands are checked by the policy (`~/.config/prompt/policy`,
`<git-root>/.prompt/policy`, then built-ins). The built-ins allow read-only
inspection commands (`git status`, `git diff`, `ls`, `rg`, `find`, …) and ask
for anything that writes or runs a program; a prompt chain is shown whole
before it runs.

Put `--` before a `prompt` command passed as arguments, or the outer chain
would parse its prompts as its own:
  prompt .exec -- prompt .tse foolad .tse.analyze
Extracted and `--print`ed commands do not need it.
)EOF";
        out += render_sink_help();
        out += R"EOF(
Execution options:
  --stdin         Feed the chain context to the command on stdin
  --print         Print the resolved command(s) without running them
  --yes           Turn policy asks into allows (never overrides a deny)
  --timeout SEC   Per-command timeout (default 600)

Examples:
  prompt .delegate "fix the test" .chat.dseek .extract .exec
  prompt .tse khodro --days 5 .chat.grok .extract command:prompt .exec
  prompt .exec git status
  prompt .exec --print git push origin main
  prompt .exec -- prompt .tse foolad .tse.analyze

)EOF";
        return out;
    }

    std::string exec_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args, {"--timeout"});
        if (!operand.empty()) {
            return "Exec " + std::string(operand);
        }
        return "Exec commands";
    }

    DANA_TOOL({
      .name           = "exec",
      .summary        = "Run a command or an AI-generated `prompt` chain and continue the chain with its output.",
      .render_help_fn = &render_help_exec,
      .step_fn        = &execute_exec,
      .role           = chain_role::sink,
      .complete_fn    = &extract::complete_selector,
      .title_fn       = &exec_title,
      .category       = dana::tool_category::core,
    });

} // namespace dana
