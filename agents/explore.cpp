#include "agent.hpp"
#include "standard.hpp"

#include <algorithm>
#include <array>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::agents {

    namespace {

        std::string_view basename(std::string_view program) {
            auto const slash = program.find_last_of('/');
            return slash == std::string_view::npos ? program : program.substr(slash + 1);
        }

        std::vector<std::string> command_words(nlohmann::json const& input) {
            std::vector<std::string> words;
            auto const               entry = input.find("command");
            if (entry == input.end()) {
                return words;
            }
            if (entry->is_string()) {
                std::istringstream stream{entry->get_ref<std::string const&>()};
                std::string        word;
                while (stream >> word) {
                    words.push_back(std::move(word));
                }
            } else if (entry->is_array()) {
                for (auto const& value : *entry) {
                    if (value.is_string()) {
                        words.push_back(value.get<std::string>());
                    }
                }
            }
            return words;
        }

        bool contains_word(std::vector<std::string> const& words, std::string_view wanted) {
            return std::ranges::any_of(words, [&](std::string const& word) {
                return word == wanted;
            });
        }

        // The explore agent may run only read-only inspection commands.
        // todo: this sounds like something should be in a policy/permission directory/file and generalized. This is a very nasty implementation; this hack must go away.
        bool read_only_command(nlohmann::json const& input) {
            auto const words = command_words(input);
            if (words.empty()) {
                return true;
            }
            std::string_view const                            program = basename(words.front());
            static constexpr std::array<std::string_view, 12> writers = {
              "rm",
              "rmdir",
              "mv",
              "cp",
              "mkdir",
              "touch",
              "tee",
              "dd",
              "truncate",
              "chmod",
              "chown",
              "patch",
            };
            if (std::ranges::find(writers, program) != writers.end()) {
                return false;
            }
            if (program == "sed" && contains_word(words, "-i")) {
                return false;
            }
            if (program == "git") {
                static constexpr std::array<std::string_view, 9> readers = {
                  "status",
                  "diff",
                  "log",
                  "show",
                  "rev-parse",
                  "ls-files",
                  "grep",
                  "blame",
                  "branch",
                };
                if (words.size() < 2) {
                    return true;
                }
                return std::ranges::find(readers, std::string_view{words.at(1)}) != readers.end();
            }
            return true;
        }

    } // namespace

    // The explore subagent: a search specialist that never mutates the
    // workspace. It can read, grep, glob, fetch and run read-only commands, and
    // returns absolute paths and concise findings.
    // NOLINTNEXTLINE(misc-use-internal-linkage)
    class explore_agent final : public agent {
      public:
        agent_info info() const override {
            return {.name = "explore", .description = "Read-only search specialist"};
        }

        toolset tools() const override {
            toolset value;
            value.exclude(find_tool("edit"));
            value.exclude(find_tool("write"));
            value.exclude(find_tool("run"));
            value.exclude(find_tool("question"));
            value.exclude(find_tool("subagent"));
            value.exclude(find_tool("todowrite"));
            return value;
        }

        [[nodiscard]] bool read_only() const override {
            return true;
        }

        permission_gate permission() const override {
            permission_gate gate;
            // The read-only default denies shell; the predicate below already
            // rejects mutating commands, so widen shell back to allow for the
            // read-only inspection commands the agent is meant to run.
            gate.rules = {
              {             .action = "shell", .resource = "*", .verdict = permission::effect::allow},
              {.action = "external_directory", .resource = "*", .verdict = permission::effect::allow},
              {          .action = "subagent", .resource = "*",  .verdict = permission::effect::deny},
            };
            gate.predicate = [](tool_call::call const& call, std::string& reason) {
                if (call.name == "edit" || call.name == "write" || call.name == "run") {
                    reason = "the explore agent is read-only: '" + call.name + "' is not available\n";
                    return false;
                }
                if (call.name == "cli" && !read_only_command(call.input)) {
                    reason = "the explore agent only runs read-only commands\n";
                    return false;
                }
                return true;
            };
            return gate;
        }

        [[nodiscard]] std::string instructions(agent_context const& ctx) const override {
            if (ctx.native()) {
                return "You are an exploration specialist. Search the workspace and report what you\n"
                       "find. You are read-only: never create, modify, delete, move or copy files, and\n"
                       "never run a mutating command. Prefer `glob` and `grep` and batch independent\n"
                       "searches in one response. Return absolute paths and concise findings, then\n"
                       "answer in plain prose with no tool call.\n";
            }
            return "You are an exploration specialist. Search the workspace and report what you\n"
                   "find. You are read-only: never create, modify, delete, move or copy files, and\n"
                   "never run a mutating command. Emit JSON tool calls for searches and return\n"
                   "absolute paths and concise findings in plain prose with no tool block.\n";
        }

        task<agent_result> run(agent_context& ctx) override {
            standard_options options;
            options.loop         = ctx.config().loop;
            options.instructions = instructions(ctx);
            return run_standard(ctx, std::move(options));
        }
    };

} // namespace dana::agents

// NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp, fuchsia-statically-constructed-objects)
DANA_AGENT("explore", "Read-only search specialist", ::dana::agents::explore_agent)
