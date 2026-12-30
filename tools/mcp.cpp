#include "../mcp/mcp_client.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/catalog_context.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_descriptor.hpp"
#include "../runtime/tool_exec.hpp"

#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    namespace {

        struct [[nodiscard]] mcp_options {
            enum struct [[nodiscard]] mode : std::uint8_t {
                connect,
                list,
                call,
            } mode = mode::connect;

            std::vector<std::string> servers; // connect: only these
            std::string              tool;    // call: the tool name
            std::string              input;   // call: a JSON object
            bool                     yes = false;
        };

        mcp_options parse_args(text::string_views args) {
            mcp_options opts;
            std::size_t index = 0;
            if (index < args.size() && (args[index] == "connect" || args[index] == "list" || args[index] == "call")) {
                std::string_view const sub = args[index++];
                if (sub == "list") {
                    opts.mode = mcp_options::mode::list;
                } else if (sub == "call") {
                    opts.mode = mcp_options::mode::call;
                    if (index >= args.size()) {
                        throw usage_error{"prompt mcp: call needs a tool name\n"};
                    }
                    opts.tool = args[index++];
                    if (index < args.size() && !std::string_view(args[index]).starts_with('-')) {
                        opts.input = args[index++];
                    }
                }
            }
            for (; index < args.size(); ++index) {
                std::string_view const arg = args[index];
                if (arg == "--yes" || arg == "-y") {
                    opts.yes = true;
                } else if (arg == "--server" && index + 1 < args.size()) {
                    opts.servers.emplace_back(args[++index]);
                } else if (arg.starts_with("--server=")) {
                    opts.servers.emplace_back(arg.substr(std::string_view{"--server="}.size()));
                } else if (arg.starts_with('-')) {
                    throw usage_error{"prompt mcp: unknown option '" + std::string(arg) + "'\n"};
                } else if (opts.mode == mcp_options::mode::connect) {
                    opts.servers.emplace_back(arg);
                } else {
                    throw usage_error{"prompt mcp: unexpected argument '" + std::string(arg) + "'\n"};
                }
            }
            return opts;
        }

        void print_config() {
            std::string error;
            auto const  servers  = mcp::load_servers(context.env().git_root, error);
            context.out()       += "config: ";
            context.out()       += mcp::config_path(context.env().git_root).string();
            context.out()       += '\n';
            if (servers.empty()) {
                context.out() += "no servers configured\n";
                return;
            }
            for (auto const& server : servers) {
                context.out() += "  ";
                context.out() += server.name;
                context.out() += "  ";
                for (std::size_t i = 0; i < server.command.size(); ++i) {
                    if (i != 0) {
                        context.out() += ' ';
                    }
                    context.out() += server.command[i];
                }
                context.out() += '\n';
            }
        }

        void print_connect(mcp::connect_report const& report) {
            if (report.servers.empty()) {
                context.out() = "no servers connected\n";
                return;
            }
            for (auto const& server : report.servers) {
                context.out() += server;
                context.out() += '\n';
            }
            context.out() += std::to_string(report.tools);
            context.out() += " tool(s) registered\n";
        }

        node_task execute_mcp() {
            mcp_options const opts = parse_args(context.args());

            if (opts.mode == mcp_options::mode::list) {
                print_config();
                co_return;
            }

            std::string         error;
            mcp::connect_report report;
            if (!mcp::connect_servers(context.env().git_root, opts.servers, report, error)) {
                throw soft_error{error + "\n"};
            }

            if (opts.mode == mcp_options::mode::connect) {
                print_connect(report);
                co_return;
            }

            // call: go through the same executor as a model tool call, so policy
            // and result handling are identical.
            tool_call::call call;
            call.name   = opts.tool;
            call.source = tool_call::call_source::tools_run;
            if (!opts.input.empty()) {
                call.input = nlohmann::json::parse(opts.input, nullptr, false);
                if (call.input.is_discarded()) [[unlikely]] {
                    throw usage_error{"prompt mcp: the input argument is not valid JSON\n"};
                }
            } else {
                call.input = nlohmann::json::object();
            }
            tool_call::take_annotation(call);

            catalog_context const ctx{
              .session_id = {},
              .workspace  = context.env().working_dir.string(),
              .prior      = &context.prior(),
              .granted    = context.granted(),
            };
            tool_execute_options run_opts;
            run_opts.yes             = opts.yes;
            tool_result const result = execute_tool(call, ctx, run_opts);
            co_yield result.content;
            if (!ok(result)) [[unlikely]] {
                throw tool_error{to_exit_code(result.status), result.content};
            }
        }

        constexpr std::string_view help_mcp =
          R"HELP(Usage: prompt mcp [connect [SERVER...] | list | call TOOL [JSON]] [--yes]

Connect to the MCP servers configured in `<git-root>/.prompt/mcp.json` (or
`$XDG_CONFIG_HOME/prompt/mcp.json`), discover their tools, and register them as
`<server>__<tool>` in the catalog for this process.

Subcommands:
  connect [SERVER...]   Connect (all, or only the named servers) and print the
                        tools that were registered
  list                  Print the configured servers without connecting
  call TOOL [JSON]      Connect, then run TOOL through the normal executor and
                        policy with the given JSON arguments

Options:
  --yes                 Turn policy asks into allows (never overrides a deny)
  -h, --help            Show this help

Config format:
  {"servers": {"name": {"command": ["npx", "-y", "server"], "env": {"K": "V"}}}}

A discovered tool obeys the same policy as a native one; a rule names the
namespaced tool, e.g. `deny dana__run`.
)HELP";

    } // namespace

    // NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
    DANA_TOOL({
      .name           = "mcp",
      .summary        = "Connect to MCP servers, discover their tools, and call them through the executor.",
      .render_help_fn = help_mcp | dana::as_help,
      .step_fn        = &execute_mcp,
      .category       = dana::tool_category::catalog,
    });

} // namespace dana
