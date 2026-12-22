#include "agent_runner.hpp"

#include "../runtime/basic_context.hpp"
#include "../runtime/co_task.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "agent_session.hpp"
#include "tool_batch.hpp"
#include "turn_driver.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::agents {

    namespace {

        void append_recent_tool_blocks(std::string& recent, std::string_view blocks) {
            constexpr std::size_t kMaxRecentBytes = std::size_t{128} * 1024;
            if (!recent.empty() && !recent.ends_with('\n')) {
                recent += '\n';
            }
            recent.append(blocks);
            if (recent.size() > kMaxRecentBytes) {
                recent.erase(0, recent.size() - kMaxRecentBytes);
            }
        }

        loop_io make_loop_io(agent_session& session, tool_batch_state& runner, std::string& recent_tool_blocks) {
            loop_io io;
            io.turn = [&session](std::string_view prompt) {
                return session.turn(prompt);
            };
            io.after_turn = [&session] {
                session.after_turn();
            };
            io.tools_failed = [&runner] {
                return runner.last_failed();
            };
            io.tools_cancelled = [&runner] {
                return runner.last_cancelled();
            };
            io.run_tools =
              [&session, &runner, &recent_tool_blocks](std::string_view answer) -> std::optional<std::string> {
                auto batch = sync_wait(runner.run_text(answer));
                if (!batch) {
                    return std::nullopt;
                }
                append_recent_tool_blocks(recent_tool_blocks, batch->blocks);
                session.append_session_text(batch->blocks);
                return std::move(batch->blocks);
            };
            io.run_native_tools = [&session, &runner, &recent_tool_blocks](
                                    std::vector<ai::native_call> const& calls) -> std::optional<std::string> {
                auto batch = sync_wait(runner.run_native(calls, session.operations()));
                if (!batch) {
                    return std::nullopt;
                }
                append_recent_tool_blocks(recent_tool_blocks, batch->blocks);
                session.append_session_text(batch->blocks);
                return std::move(batch->blocks);
            };
            io.status = [&session](std::string_view text) {
                session.ui().status(text);
            };
            io.set_final_step = [&session](bool final) {
                session.set_final_step(final);
            };
            io.pending_background = [&session] {
                return session.pending_background();
            };
            return io;
        }

        void finish_agent_run(agent_session& session, loop_result const& result) {
            session.save();
            if (result.status != 0) {
                throw soft_error{"ai.agent: " + result.error + "\n",
                                 std::string(context.out()),
                                 context.no_clipboard(),
                                 context.input().piped()};
            }
            if (result.cancelled) {
                throw tool_error{130,
                                 "ai.agent: cancelled\n",
                                 std::string(context.out()),
                                 context.no_clipboard(),
                                 context.input().piped()};
            }
            if (result.exhausted) {
                session.ui().status("! stopped after " + std::to_string(result.turns) +
                                    " turns while the model was still calling tools\n");
            }

            std::string const out =
              session.aliases().reveal(session.flags().transcript ? result.transcript : result.answer);
            context.set_output(out);
            context.published().set(fact_keys::ai_provider, session.provider());
            context.published().set(fact_keys::agent, session.flags().agent);
            if (!session.aliases().empty()) {
                context.published().set(fact_keys::path_alias, alias::encode(session.aliases()));
            }
            if (!out.empty()) {
                context.published().set(fact_keys::ai_answer, out);
            }
        }

    } // namespace

    node_task run_agent_loop(agent_session& session) {
        session.start();
        resolved_permission resolved = session.resolve(permission_gate{});
        tool_batch_state    runner   = [&] {
            dynamic_scope scope{session.agent_view()};
            return tool_batch_state(
              session.aliases(),
              session.flags(),
              session.ui(),
              std::move(resolved),
              session.snapshot(),
              session.tools());
        }();
        std::string recent;
        loop_io     io     = make_loop_io(session, runner, recent);
        auto        result = co_await run_turn_driver(
          session.initial_prompt(),
          session.make_loop_options(),
          std::move(io),
          standard_policy(session.tools().can_edit()));
        finish_agent_run(session, result);
    }

} // namespace dana::agents
