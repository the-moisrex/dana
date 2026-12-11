#include "../ai/agent_loop.hpp"
#include "../ai/sink_session.hpp"
#include "../runtime/tool_call.hpp"
#include "agent.hpp"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace dana::agents {

    namespace {
        // Chat providers keep a conservative turn cap because the site owns its
        // history. Native API loops are compaction-bounded.
        constexpr int kChatMaxTurns = 25;
    } // namespace

    // NOLINTNEXTLINE(cppcoreguidelines-avoid-reference-coroutine-parameters)
    task<agent_result> loop_agent::run(agent_context& ctx, std::string_view input) {
        ai::agent_loop_options options;
        configure(options);
        if (options.max_turns == 0 && !ctx.native()) {
            options.max_turns = kChatMaxTurns;
        }

        std::string initial  = "# Agent\n\n";
        initial             += instructions(ctx);
        initial             += "\n# Task\n\n";
        initial             += input;
        initial             += '\n';

        ai::agent_loop_io loop_io;
        loop_io.status = [](std::string_view) {};

        loop_io.turn = [&ctx](std::string_view prompt) -> ai::turn_result {
            auto* session = ctx.session();
            if (session == nullptr || session->chat == nullptr || session->instance == nullptr) {
                ai::turn_result result;
                result.status = 1;
                return result;
            }
            auto const turn_opts = ai::make_turn_options(session->options, *session->chat);
            auto const out       = [](std::string_view) {};
            auto const err       = [](std::string_view) {};
            return ai::run_turn(*session->chat, *session->instance, prompt, turn_opts, out, err);
        };

        loop_io.run_tools = [&ctx](std::string_view answer) -> std::optional<std::string> {
            auto const calls = tool_call::extract(answer);
            if (calls.empty()) {
                return std::nullopt;
            }
            std::string blocks;
            for (auto const& call : calls) {
                tool_result const result = ctx.run_tool_now(call);
                ctx.append(result);
                blocks += tool_call::format_result(call, result.content, result.exit_code, ok(result));
            }
            return blocks;
        };

        loop_io.run_native_tools = [&ctx](std::vector<ai::native_call> const& calls) -> std::optional<std::string> {
            if (calls.empty()) {
                return std::nullopt;
            }
            auto* session = ctx.session();
            if (session == nullptr || session->chat == nullptr) {
                return std::nullopt;
            }
            std::string                          blocks;
            std::vector<ai::tool_result_message> results;
            for (auto const& native : calls) {
                tool_call::call call;
                call.id                  = native.id;
                call.name                = native.name;
                call.input               = native.arguments;
                call.source              = tool_call::call_source::native;
                tool_result const result = ctx.run_tool_now(call);
                ctx.append(result);
                results.push_back({.call_id = native.id, .content = result.content});
                blocks += tool_call::format_result(call, result.content, result.exit_code, ok(result));
            }
            session->chat->append_tool_results(results);
            return blocks;
        };

        ai::agent_loop_result const loop = ai::run_agent_loop(initial, options, loop_io);

        agent_result result;
        result.answer     = loop.answer;
        result.transcript = loop.transcript;
        result.context    = ctx.context();
        result.turns      = loop.turns;
        result.status     = loop.status;
        result.error      = loop.error;
        co_return result;
    }

} // namespace dana::agents
