#include "../acp/client.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/policy.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_registry.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    namespace {

        struct [[nodiscard]] acp_options {
            enum struct [[nodiscard]] mode : std::uint8_t {
                list,
                run,
            } mode = mode::run;

            std::string              agent;
            std::string              session;
            std::filesystem::path    cwd;
            bool                     yes = false;
            std::vector<std::string> text;
        };

        acp_options parse_args(basic_context const& v) {
            acp_options opts;
            std::size_t i = 0;
            if (i < v.args().size() && v.args()[i] == "list") {
                opts.mode = acp_options::mode::list;
                ++i;
            } else if (i < v.args().size() && v.args()[i] == "run") {
                ++i;
            }
            if (opts.mode == acp_options::mode::run && i < v.args().size() &&
                !std::string_view(v.args()[i]).starts_with('-'))
            {
                opts.agent = v.args()[i++];
            }
            for (; i < v.args().size(); ++i) {
                std::string_view const arg = v.args()[i];
                if (arg == "--yes" || arg == "-y") {
                    opts.yes = true;
                } else if (arg == "--cwd" && i + 1 < v.args().size()) {
                    opts.cwd = std::string(v.args()[++i]);
                } else if (arg.starts_with("--cwd=")) {
                    opts.cwd = std::string(arg.substr(std::string_view{"--cwd="}.size()));
                } else if (arg == "--session" && i + 1 < v.args().size()) {
                    opts.session = v.args()[++i];
                } else if (arg.starts_with("--session=")) {
                    opts.session = std::string(arg.substr(std::string_view{"--session="}.size()));
                } else if (arg.starts_with('-') && opts.mode == acp_options::mode::run && opts.agent.empty()) {
                    throw usage_error{"prompt acp: unknown option '" + std::string(arg) + "'\n"};
                } else {
                    opts.text.emplace_back(arg);
                }
            }
            return opts;
        }

        std::string joined_text(std::vector<std::string> const& parts) {
            std::string out;
            for (std::size_t i = 0; i < parts.size(); ++i) {
                if (i != 0) {
                    out += ' ';
                }
                out += parts[i];
            }
            return out;
        }

        void print_agents(basic_context& v) {
            std::string error;
            auto const  agents  = acp::load_agents(v.env().git_root, error);
            v.out()            += "config: ";
            v.out()            += acp::agents_path(v.env().git_root).string();
            v.out()            += '\n';
            if (agents.empty()) {
                v.out() += "no agents configured\n";
                return;
            }
            for (auto const& agent : agents) {
                v.out() += "  ";
                v.out() += agent.name;
                v.out() += "  ";
                for (std::size_t i = 0; i < agent.command.size(); ++i) {
                    if (i != 0) {
                        v.out() += ' ';
                    }
                    v.out() += agent.command[i];
                }
                v.out() += '\n';
            }
        }

        acp::agent_config find_agent(basic_context const& v, std::string const& name) {
            std::string error;
            auto const  agents = acp::load_agents(v.env().git_root, error);
            for (auto const& agent : agents) {
                if (agent.name == name) {
                    return agent;
                }
            }
            throw soft_error{
              "prompt acp: no agent named '" + name + "' (see " + acp::agents_path(v.env().git_root).string() + ")\n"};
        }

        void run_agent(basic_context& v, acp_options const& opts) {
            if (opts.agent.empty()) {
                throw usage_error{"prompt acp: run needs an agent name\n"};
            }
            std::string const text = joined_text(opts.text);
            if (text.empty()) {
                throw usage_error{"prompt acp: run needs prompt text\n"};
            }

            acp::agent_config config = find_agent(v, opts.agent);
            if (!opts.cwd.empty()) {
                config.cwd = opts.cwd;
            }
            std::filesystem::path const cwd =
              config.cwd.empty() ? v.env().working_dir : std::filesystem::absolute(config.cwd);

            std::string error;
            auto        connection = acp::client::connect(config, error);
            if (!connection) {
                throw soft_error{error + "\n"};
            }
            if (!connection->initialize(error)) {
                throw soft_error{error + "\n"};
            }

            policy::engine engine(v.env());
            connection->set_policy(&engine, cwd);

            std::string session_id = opts.session;
            if (session_id.empty()) {
                auto created = connection->new_session(cwd, error);
                if (!created) {
                    throw soft_error{error + "\n"};
                }
                session_id = *created;
            } else if (!connection->load_session(session_id, cwd, error)) {
                throw soft_error{error + "\n"};
            }

            auto const stop = connection->prompt(
              session_id,
              text,
              [&v](acp::session_update_info const& update) {
                  if (!update.text.empty()) {
                      v.out() += update.text;
                      if (update.text.back() != '\n') {
                          v.out() += '\n';
                      }
                  } else if (update.kind == "tool_call" || update.kind == "tool_call_update") {
                      v.out() += "[tool] ";
                      v.out() += update.tool_call_id;
                      if (!update.title.empty()) {
                          v.out() += " ";
                          v.out() += update.title;
                      }
                      if (!update.status.empty()) {
                          v.out() += " (";
                          v.out() += update.status;
                          v.out() += ')';
                      }
                      v.out() += '\n';
                  }
              },
              error);
            if (!stop) {
                throw soft_error{error + "\n"};
            }
        }

        void execute_acp_impl(basic_context& v) {
            acp_options const opts = parse_args(v);
            if (opts.mode == acp_options::mode::list) {
                print_agents(v);
                return;
            }
            run_agent(v, opts);
        }

        static node_task execute_acp(basic_context& ctx) {
            execute_acp_impl(ctx);
            co_return;
        }

        void render_help_acp(std::ostream& os) {
            os << R"EOF(Usage: prompt acp [list | run AGENT [--cwd DIR] [--session ID] TEXT...]

Connect to an external Agent Client Protocol (ACP) agent over stdio, run one
prompt turn, and print the streamed session updates.

Agents are configured in `<git-root>/.prompt/acp.json` (or
`$XDG_CONFIG_HOME/prompt/acp.json`):

  {"agents": {"name": {"command": ["agent", "--acp"], "env": {"K": "V"}}}}

Subcommands:
  list                  Print the configured agents without connecting
  run AGENT TEXT...     Start a session (or resume --session ID) and prompt it

Options:
  --cwd DIR             Workspace for the session (default: the agent's cwd)
  --session ID          Load an existing session instead of creating one
  -h, --help            Show this help

A remote agent's session/request_permission request is answered by the local
policy engine, so the remote agent cannot widen what this machine allows.
)EOF";
        }

    } // namespace

    // NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
    DANA_TOOL({
      .name           = "acp",
      .summary        = "Connect to an external ACP agent, run a prompt, and stream its updates.",
      .render_help_fn = &render_help_acp,
      .step_fn        = &execute_acp,
      .category       = dana::tool_category::ai,
    });

} // namespace dana
