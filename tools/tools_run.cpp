#include "../runtime/agent.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/sink.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_exec.hpp"
#include "../runtime/tool_registry.hpp"

#include <cstddef>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    namespace {

        struct run_options {
            bool print_only     = false;
            bool list_only      = false;
            bool json           = false;
            bool yes            = false;
            bool abort_on_error = false;
        };

        run_options parse_run_args(basic_context const& v) {
            run_options opts;
            for (std::size_t i = 0; i < v.args().size(); ++i) {
                std::string_view const arg = v.args()[i];
                if (arg == "--print") {
                    opts.print_only = true;
                } else if (arg == "--list") {
                    opts.list_only = true;
                } else if (arg == "--json") {
                    opts.json = true;
                } else if (arg == "--yes") {
                    opts.yes = true;
                } else if (arg == "--on-call-error") {
                    if (++i >= v.args().size()) {
                        throw usage_error{"tools.run: --on-call-error needs abort or continue\n"};
                    }
                    std::string_view const value = v.args()[i];
                    if (value == "abort") {
                        opts.abort_on_error = true;
                    } else if (value == "continue") {
                        opts.abort_on_error = false;
                    } else {
                        throw usage_error{"tools.run: --on-call-error needs abort or continue\n"};
                    }
                } else if (arg == "--on-call-error=continue") {
                    opts.abort_on_error = false;
                } else if (arg == "--on-call-error=abort") {
                    opts.abort_on_error = true;
                } else {
                    throw usage_error{"tools.run: unknown option " + std::string(arg) + "\n"};
                }
            }
            return opts;
        }

    } // namespace

    static node_task execute_tools_run(basic_context& v) {
        run_options const opts = parse_run_args(v);

        auto const calls = tool_call::extract(v.text());
        if (calls.empty()) {
            v.diagnostic_buffer() = "prompt tools.run: no tool calls in the context\n";
            co_return;
        }

        if (opts.list_only) {
            for (auto const& call : calls) {
                v.diagnostic_buffer() += "tool: " + call.name + " " + call.input.dump() + "\n";
            }
            co_return;
        }

        if (opts.print_only) {
            for (auto const& call : calls) {
                std::vector<std::string> argv = tool_call::to_argv(call);
                std::vector<std::string> chain{"prompt", call.name};
                chain.insert(chain.end(), argv.begin(), argv.end());
                {
                    std::string const dana_yield_chunk(agent::join_argv(chain));
                    co_yield std::string_view(dana_yield_chunk);
                }
                co_yield std::string_view("\n");
            }
            co_return;
        }

        tool_batch_options exec_options;
        exec_options.yes            = opts.yes;
        exec_options.abort_on_error = opts.abort_on_error;
        exec_options.json           = opts.json;
        auto const outcome          = run_tools_in_text(v, v.text(), exec_options);
        {
            std::string const dana_yield_chunk(
              opts.json ? outcome.json_report : tool_call::replace_calls(v.text(), outcome.blocks));
            co_yield std::string_view(dana_yield_chunk);
        }
    }

    static void render_help_tools_run(std::ostream& os) {
        os << R"EOF(Usage: prompt <prompts...> .tools.run [--print] [--list] [--json]
                                          [--on-call-error abort|continue] [--yes]

Run the tool calls in the accumulated context and replace it with their results.
A call is a fenced ```json block emitted by an AI answer:

  {"tool": "grep", "input": {"pattern": "TODO", "path": "src"}}

Several calls can share one block as a `calls` array; a later item may omit
`tool` and `path`/`file` to reuse the previous call's:

  {"calls": [
    {"tool": "edit", "path": "src/a.cpp", "line": 10, "new": "  return x;"},
    {"line": 20, "new": "  return y;"}
  ]}

Inline markup is accepted too, so a DeepSeek-style answer works unchanged:

  <｜126｜ calls>
  <｜126｜ invoke name="grep">
  <｜126｜ parameter name="pattern" string="true">TODO</｜126｜ parameter>
  </｜126｜ invoke>
  </｜126｜ calls>

Each call is resolved to a registered prompt that declares an input schema, its
input is parsed into argv, and the call is checked by the policy. `edit` and
`write` are allowed when their target is inside the git root; a plain `cli`
command is checked as the command it will run, so the built-in read-only
allowlist (`git status`, `rg`, `find`, …) applies. The prompt runs in-process,
and the result is fed back as a `### Tool: <name>` block, so a following
`.ai.reply` continues the conversation with the results.

No calls in the context is not an error: the sink leaves the context unchanged
and notes it on stderr, so a plain answer still flows to the next segment.

)EOF";
        render_sink_help(os);
        os << R"EOF(
Tool options:
  --print                  Print the resolved `prompt ...` commands without running
  --list                   List the calls on stderr and keep the context
  --json                   Emit a JSON array of {tool, input, ok, exit, output}
  --on-call-error MODE     abort or continue after a failed call (default: continue)
  --yes                    Turn policy asks into allows (never overrides a deny)

Examples:
  prompt .note "find the TODOs" .tools --for chat --category core .chat.dseek .tools.run
  prompt .note "read main.cpp" .tools --for chat .chat.gap .tools.run --print
  prompt .note "..." .tools --for chat .chat.dseek .tools.run .ai.reply

See also: `.tools` (the catalog), `.exec` (run an argv command), `.extract`.

)EOF";
    }

    DANA_TOOL({
      .name           = "tools.run",
      .summary        = "Run the tool calls in the chain context (from an AI answer) and continue with their results.",
      .render_help_fn = &render_help_tools_run,
      .step_fn        = &execute_tools_run,
      .role           = chain_role::sink,
      .category       = dana::tool_category::catalog,
    });

} // namespace dana
