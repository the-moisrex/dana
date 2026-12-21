#include "../runtime/policy.hpp"

#include "../runtime/errors.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_registry.hpp"

#include <cstddef>
#include <nlohmann/json.hpp>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    namespace {

        struct [[nodiscard]] policy_list_options {
            bool                                  json = false;
            bool                                  user = false;
            std::optional<policy::engine::action> verdict;
        };

        [[nodiscard]] policy::engine::action parse_verdict(std::string_view value) {
            if (value == "allow") {
                return policy::engine::action::allow;
            }
            if (value == "ask") {
                return policy::engine::action::ask;
            }
            if (value == "deny") {
                return policy::engine::action::deny;
            }
            throw usage_error{"prompt policy.list: --verdict expects allow, ask or deny\n"};
        }

        [[nodiscard]] policy_list_options parse_list_args(text::string_views args) {
            policy_list_options opts;
            for (std::size_t i = 0; i < args.size(); ++i) {
                std::string_view const arg = args[i];
                if (arg == "--json") {
                    opts.json = true;
                } else if (arg == "--user") {
                    opts.user = true;
                } else if (arg == "--verdict") {
                    if (i + 1 >= args.size()) {
                        throw usage_error{"prompt policy.list: --verdict needs a value\n"};
                    }
                    opts.verdict = parse_verdict(args[++i]);
                } else {
                    throw usage_error{"prompt policy.list: unknown option '" + std::string(arg) + "'\n"};
                }
            }
            return opts;
        }

        [[nodiscard]] std::string rule_line(policy::engine::rule_info const& rule) {
            std::string line  = std::string(policy::action_name(rule.verdict));
            line             += ' ';
            line             += rule.program;
            for (auto const& arg : rule.args) {
                line += ' ';
                line += arg;
            }
            line += "  [";
            line += policy::source_name(rule.source);
            if (rule.hard) {
                line += ", hard";
            }
            line += ']';
            return line;
        }

        void execute_policy_list_impl(basic_context& v) {
            policy_list_options const opts = parse_list_args(v.args());
            policy::engine const      engine(v.env());

            std::vector<policy::engine::rule_info> const rules = engine.rules();
            nlohmann::json                               array = nlohmann::json::array();
            for (auto const& rule : rules) {
                if (opts.user && rule.source != policy::engine::source_user) {
                    continue;
                }
                if (opts.verdict.has_value() && rule.verdict != *opts.verdict) {
                    continue;
                }
                if (opts.json) {
                    nlohmann::json args = nlohmann::json::array();
                    for (auto const& arg : rule.args) {
                        args.push_back(arg);
                    }
                    array.push_back(nlohmann::json{
                      {"verdict", std::string(policy::action_name(rule.verdict))},
                      {"program",                                   rule.program},
                      {   "args",                                std::move(args)},
                      { "source",  std::string(policy::source_name(rule.source))},
                      {   "hard",                                      rule.hard},
                    });
                    continue;
                }
                v.out() += rule_line(rule);
                v.out() += '\n';
            }
            if (opts.json) {
                v.out() += array.dump(2);
                v.out() += '\n';
            }
            if (!opts.json && v.out().empty()) {
                v.out() = "no matching policy rules\n";
            }
        }

        static node_task execute_policy_list(basic_context& ctx) {
            execute_policy_list_impl(ctx);
            co_return;
        }

        void execute_policy_reset_impl(basic_context& v) {
            bool yes = false;
            for (auto const& arg : v.args()) {
                if (arg == "--yes" || arg == "-y") {
                    yes = true;
                } else {
                    throw usage_error{"prompt policy.reset: unknown option '" + std::string(arg) + "'\n"};
                }
            }
            if (!yes) {
                throw soft_error{"prompt policy.reset: this clears your user policy; pass --yes to confirm\n"};
            }

            policy::engine engine(v.env());
            if (engine.user_policy().empty()) {
                throw soft_error{"prompt policy.reset: no user policy location (set XDG_CONFIG_HOME or HOME)\n"};
            }
            if (!engine.reset_user_policy()) {
                throw soft_error{"prompt policy.reset: could not write " + engine.user_policy().string() + "\n"};
            }
            v.out() = "reset " + engine.user_policy().string() + "\n";
        }

        static node_task execute_policy_reset(basic_context& ctx) {
            execute_policy_reset_impl(ctx);
            co_return;
        }

        void render_help_policy_list(std::ostream& os) {
            os << R"EOF(Usage: prompt policy.list [--json] [--user] [--verdict allow|ask|deny]

Print the effective command policy in evaluation order: the verdict, the
matched program and argument prefix, and the source that contributed the rule.
Hard restrictions are marked `hard`; they cannot be overridden by any user rule.

Options:
  --json                Emit a JSON array instead of one rule per line
  --user                Only show rules from $XDG_CONFIG_HOME/prompt/policy
  --verdict NAME        Only show rules with this verdict (allow, ask, deny)
  -h, --help            Show this help
)EOF";
        }

        void render_help_policy_reset(std::ostream& os) {
            os << R"EOF(Usage: prompt policy.reset --yes

Clear the user policy file ($XDG_CONFIG_HOME/prompt/policy, or
~/.config/prompt/policy). The write is atomic, uses mode 0600, and replaces the
directory entry rather than writing through a symlink, so a symlinked policy
cannot redirect the reset. Project and environment rules are untouched.
)EOF";
        }

    } // namespace

    // NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
    DANA_TOOL({
      .name           = "policy.list",
      .summary        = "Print the effective command policy with each rule's source and verdict.",
      .render_help_fn = &render_help_policy_list,
      .step_fn        = &execute_policy_list,
      .category       = dana::tool_category::core,
    });

    // NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
    DANA_TOOL({
      .name           = "policy.reset",
      .summary        = "Clear the user command policy file (atomic, 0600, symlink-safe).",
      .render_help_fn = &render_help_policy_reset,
      .step_fn        = &execute_policy_reset,
      .category       = dana::tool_category::core,
    });

} // namespace dana
