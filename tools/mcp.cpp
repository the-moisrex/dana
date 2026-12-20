#include "../mcp/mcp_client.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_exec.hpp"
#include "../runtime/tool_registry.hpp"

#include <cstddef>
#include <nlohmann/json.hpp>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>
#include <cstdint>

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
            std::size_t i = 0;
            if (i < args.size() && (args[i] == "connect" || args[i] == "list" || args[i] == "call")) {
                std::string_view const sub = args[i++];
                if (sub == "list") {
                    opts.mode = mcp_options::mode::list;
                } else if (sub == "call") {
                    opts.mode = mcp_options::mode::call;
                    if (i >= args.size()) {
                        throw usage_error{"prompt mcp: call needs a tool name\n"};
                    }
                    opts.tool = args[i++];
                    if (i < args.size() && !std::string_view(args[i]).starts_with('-')) {
                        opts.input = args[i++];
                    }
                }
            }
            for (; i < args.size(); ++i) {
                std::string_view const arg = args[i];
                if (arg == "--yes" || arg == "-y") {
                    opts.yes = true;
                } else if (arg == "--server" && i + 1 < args.size()) {
                    opts.servers.emplace_back(args[++i]);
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

        void print_config(view const& v, result& r) {
            std::string error;
            auto const  servers  = mcp::load_servers(env_of(v).git_root, error);
            r.out               += "config: ";
            r.out               += mcp::config_path(env_of(v).git_root).string();
            r.out               += '\n';
            if (servers.empty()) {
                r.out += "no servers configured\n";
                return;
            }
            for (auto const& server : servers) {
                r.out += "  ";
                r.out += server.name;
                r.out += "  ";
                for (std::size_t i = 0; i < server.command.size(); ++i) {
                    if (i != 0) {
                        r.out += ' ';
                    }
                    r.out += server.command[i];
                }
                r.out += '\n';
            }
        }

        void print_connect(mcp::connect_report const& report, result& r) {
            if (report.servers.empty()) {
                r.out = "no servers connected\n";
                return;
            }
            for (auto const& server : report.servers) {
                r.out += server;
                r.out += '\n';
            }
            r.out += std::to_string(report.tools);
            r.out += " tool(s) registered\n";
        }

        void execute_mcp(view const& v, result& r) {
            mcp_options const opts = parse_args(v.args);

            if (opts.mode == mcp_options::mode::list) {
                print_config(v, r);
                return;
            }

            std::string         error;
            mcp::connect_report report;
            if (!mcp::connect_servers(env_of(v).git_root, opts.servers, report, error)) {
                throw soft_error{error + "\n"};
            }

            if (opts.mode == mcp_options::mode::connect) {
                print_connect(report, r);
                return;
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

            catalog_context const ctx{
              .session_id = {},
              .workspace  = env_of(v).working_dir.string(),
              .prior      = &prior_of(v),
              .granted    = access_of(v),
            };
            tool_execute_options run_opts;
            run_opts.yes             = opts.yes;
            tool_result const result = execute_tool(v, call, ctx, run_opts);
            r.out                    = result.content;
            if (!ok(result)) [[unlikely]] {
                throw tool_error{to_exit_code(result.status), result.content};
            }
        }

        void render_help_mcp(std::ostream& os) {
            os << R"EOF(Usage: prompt mcp [connect [SERVER...] | list | call TOOL [JSON]] [--yes]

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
)EOF";
        }

    } // namespace

    // NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
    DANA_TOOL({
      .name           = "mcp",
      .summary        = "Connect to MCP servers, discover their tools, and call them through the executor.",
      .execute_fn     = &execute_mcp,
      .render_help_fn = &render_help_mcp,
      .category       = dana::tool_category::catalog,
    });

} // namespace dana
