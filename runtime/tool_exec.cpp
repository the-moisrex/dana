#include "tool_exec.hpp"

#include "./basic_context.hpp"
#include "./catalog_context.hpp"
#include "background.hpp"
#include "co_task.hpp"
#include "errors.hpp"
#include "json_schema.hpp"
#include "policy.hpp"
#include "tool_registry.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana {

    namespace {

        std::string body_of(basic_context const& res) {
            std::string body{res.out()};
            if (!res.diagnostic_buffer().empty()) {
                if (!body.empty() && !body.ends_with('\n')) {
                    body += '\n';
                }
                body += res.diagnostic_buffer();
            }
            return body;
        }

        std::string body_of(tool_error const& err) {
            std::string            body    = std::string(err.partial_output());
            std::string_view const message = err.what();
            if (!message.empty()) {
                if (!body.empty() && !body.ends_with('\n')) {
                    body += '\n';
                }
                body += message;
            }
            return body;
        }

        // The policy subject for an MCP tool call: the tool name is the program,
        // and each argument becomes a `key=value` token so a rule can match on
        // it and the approval prompt shows what will be sent.
        std::vector<std::string> remote_policy_argv(nlohmann::json const& input) {
            std::vector<std::string> argv;
            if (!input.is_object()) {
                return argv;
            }
            for (auto const& [key, value] : input.items()) {
                std::string token(key);
                token += '=';
                token += value.is_string() ? value.get<std::string>() : value.dump();
                argv.push_back(std::move(token));
            }
            return argv;
        }

        bool contains(std::string_view haystack, std::string_view needle) {
            return haystack.contains(needle);
        }

        bool is_cancelled(std::string_view message) {
            return contains(message, "cancelled") || contains(message, "canceled");
        }

        bool is_timeout(std::string_view message) {
            return contains(message, "timeout") || contains(message, "timed out");
        }

        // Keep the model-facing content bounded. Back off to a UTF-8 boundary so
        // a multi-byte character is never split.
        std::string truncate_content(std::string content, std::size_t max_bytes) {
            constexpr std::uint8_t continuation_mask = 0xC0U;
            constexpr std::uint8_t continuation_bits = 0x80U;
            if (max_bytes == 0 || content.size() <= max_bytes) {
                return content;
            }
            std::size_t cut = max_bytes;
            while (cut > 0 && (static_cast<std::uint8_t>(content.at(cut)) & continuation_mask) == continuation_bits) {
                --cut;
            }
            content.resize(cut);
            content += "\n[truncated: content exceeded ";
            content += std::to_string(max_bytes);
            content += " bytes]\n";
            return content;
        }

        // The message a caller propagates or shows when the result carries no
        // custom detail of its own.
        std::string failure_message(tool_result const& result) {
            return result.error_message.empty() ? std::string(default_message(result.status)) : result.error_message;
        }

        // Authorize one call. When a semantic policy is supplied it is the only
        // gate: the call becomes an `(action, resource)` request and the
        // transport's `ask` settles an `ask`. Otherwise the legacy command
        // policy engine evaluates the argv. Returns nullopt when allowed.
        std::optional<tool_result> authorize_call(
          tool_call::call const&          call,
          tool_descriptor const&          desc,
          tool_execute_options const&     opts,
          policy::engine&                 engine,
          std::vector<std::string> const& argv,
          environment const&              env) {
            if (opts.permission_policy != nullptr) {
                auto const denied = [&call](permission::outcome const& verdict) {
                    tool_result out;
                    out.call_id = call.id;
                    out.name    = call.name;
                    out.status  = verdict.verdict == permission::effect::deny
                                    ? tool_status::permission_denied
                                    : tool_status::cancelled;
                    out.error_message =
                      verdict.feedback.empty() ? "tool call denied by permission policy\n" : verdict.feedback;
                    out.content = out.error_message;
                    return out;
                };
                auto const action = permission::action_for(call.name, desc.permission_action);
                // The workspace boundary comes first: a path outside the project
                // asks `external_directory`, then the action's own rule still
                // applies. This mirrors the target's ordering.
                auto const root   = env.git_root.empty() ? env.working_dir : env.git_root;
                auto const boundaries =
                  permission::external_boundaries_for_call(action, call.name, call.input, root, env.working_dir);
                if (!boundaries.empty()) {
                    permission::request external;
                    external.action    = "external_directory";
                    external.resources = boundaries;
                    external.save      = boundaries;
                    external.message   = "allow access outside the workspace?";
                    auto const verdict =
                      permission::assert_request(*opts.permission_policy, external, opts.ask, opts.yes, opts.on_always);
                    if (!verdict.approved) {
                        return denied(verdict);
                    }
                }
                permission::request req;
                req.action    = std::string(action);
                req.resources = permission::resources_for(call.name, call.input);
                req.save      = permission::save_for(call.name, call.input);
                req.message   = "allow " + req.action + "?";
                auto const verdict =
                  permission::assert_request(*opts.permission_policy, req, opts.ask, opts.yes, opts.on_always);
                if (verdict.approved) {
                    return std::nullopt;
                }
                return denied(verdict);
            }

            engine.set_yes(opts.yes || engine.yes());
            try {
                engine.require_tool(call.name, argv);
            } catch (tool_error const& err) {
                tool_result out;
                out.call_id       = call.id;
                out.name          = call.name;
                out.status        = is_cancelled(err.what()) ? tool_status::cancelled : tool_status::permission_denied;
                out.error_message = err.what();
                out.content       = body_of(err);
                return out;
            }
            return std::nullopt;
        }

        void record(tool_batch_result&      out,
                    nlohmann::ordered_json& report,
                    tool_call::call const&  call,
                    std::string_view        body,
                    tool_status             status) {
            bool const succeeded = status == tool_status::ok || status == tool_status::running;
            int const  code      = to_exit_code(status);
            out.results.push_back({
              .name      = call.name,
              .input     = call.input,
              .output    = std::string(body),
              .exit_code = code,
              .ok        = succeeded,
            });
            report.push_back(nlohmann::ordered_json{
              {  "tool",  call.name},
              { "input", call.input},
              {    "ok",  succeeded},
              {  "exit",       code},
              {"output",       body},
            });
        }

    } // namespace

    namespace {

        // The fixed per-call pipeline as ordered step functions. Each step
        // returns false when it has produced a final result (or short-circuited
        // on an error); the order below is the security/authorization contract.
        struct exec_pipeline {
            tool_call::call const*      call = nullptr;
            catalog_context const*      ctx  = nullptr;
            tool_execute_options const* opts = nullptr;
            tool_result*                out  = nullptr;

            tool_descriptor const*          desc = nullptr;
            std::unique_ptr<policy::engine> owned_engine;
            policy::engine*                 engine = nullptr;
            std::vector<std::string>        argv;
        };

        policy::engine& ensure_engine(exec_pipeline& state) {
            if (state.engine == nullptr) {
                state.owned_engine = std::make_unique<policy::engine>(context.env());
                if (chain_scope const* const scope = context.scope()) {
                    state.owned_engine->add_grants(scope->grants);
                    state.owned_engine->set_yes(scope->yes);
                    state.owned_engine->set_ask(scope->permission_ask);
                }
                state.engine = state.owned_engine.get();
            }
            return *state.engine;
        }

        bool step_resolve(exec_pipeline& state) {
            auto const& opts = *state.opts;
            auto const& call = *state.call;
            auto&       out  = *state.out;
            state.desc       = find_tool(call.name);
            if (state.desc == nullptr) {
                if (opts.snapshot != nullptr && opts.snapshot->contains(call.name)) {
                    out.status        = tool_status::unavailable;
                    out.error_message = "'" + call.name + "' disappeared since the catalog snapshot\n";
                } else {
                    out.status        = tool_status::unknown_tool;
                    out.error_message = "unknown tool '" + call.name + "'\n";
                }
                out.content = out.error_message;
                return false;
            }
            return true;
        }

        bool step_snapshot(exec_pipeline& state) {
            auto const& opts = *state.opts;
            auto const& call = *state.call;
            auto&       out  = *state.out;
            if (opts.snapshot == nullptr) {
                return true;
            }
            if (auto const* entry = opts.snapshot->find(call.name);
                entry != nullptr && tool_schema_fingerprint(*state.desc) != entry->fingerprint)
            {
                out.status        = tool_status::unavailable;
                out.error_message = "'" + call.name + "' changed since the catalog snapshot\n";
                out.content       = out.error_message;
                return false;
            }
            return true;
        }

        bool step_availability(exec_pipeline& state) {
            auto const& call = *state.call;
            auto&       out  = *state.out;
            if (state.desc->tool_available_fn != nullptr && !state.desc->tool_available_fn(*state.ctx)) {
                out.status        = tool_status::unavailable;
                out.error_message = "'" + call.name + "' is not available in this session\n";
                out.content       = out.error_message;
                return false;
            }
            return true;
        }

        bool step_capability(exec_pipeline& state) {
            auto const&  call     = *state.call;
            auto&        out      = *state.out;
            access const granted  = context.granted() & state.ctx->granted;
            access const required = required_for_call(*state.desc, call);
            if (!covers(granted, required)) {
                access const missing = required & ~granted;
                out.status           = tool_status::permission_denied;
                out.error_message    = "'" + call.name + "' requires capability '" + to_string(required) +
                                       "' (missing capability: " + to_string(missing) + ")\n";
                out.content          = out.error_message;
                return false;
            }
            return true;
        }

        bool step_authorize_agent(exec_pipeline& state) {
            auto const& opts = *state.opts;
            auto const& call = *state.call;
            auto&       out  = *state.out;
            if (!opts.authorize) {
                return true;
            }
            std::string reason;
            if (!opts.authorize(call, reason)) {
                out.status        = tool_status::permission_denied;
                out.error_message = reason.empty() ? "tool call denied by the agent\n" : reason;
                out.content       = out.error_message;
                return false;
            }
            return true;
        }

        bool step_remote(exec_pipeline& state) {
            auto const& opts = *state.opts;
            auto const& call = *state.call;
            auto&       out  = *state.out;
            if (state.desc->remote_exec_fn == nullptr) {
                return true;
            }
            auto&                          engine      = ensure_engine(state);
            std::vector<std::string> const policy_argv = remote_policy_argv(call.input);
            if (!opts.authorized) {
                if (auto denied = authorize_call(call, *state.desc, opts, engine, policy_argv, context.env())) {
                    out = std::move(*denied);
                    return false;
                }
            }
            try {
                out = state.desc->remote_exec_fn(call, *state.ctx);
            } catch (tool_error const& err) {
                out.status        = is_timeout(err.what()) ? tool_status::timeout : tool_status::internal_error;
                out.error_message = err.what();
                out.content       = body_of(err);
            } catch (std::exception const& err) {
                out.status        = tool_status::internal_error;
                out.error_message = err.what();
                out.content       = err.what();
            }
            out.call_id = call.id;
            out.name    = call.name;
            out.content = truncate_content(std::move(out.content), opts.max_content_bytes);
            return false;
        }

        bool step_argv(exec_pipeline& state) {
            auto const& call = *state.call;
            auto&       out  = *state.out;
            try {
                state.argv = tool_call::to_argv(call);
            } catch (tool_error const& err) {
                out.status        = tool_status::invalid_arguments;
                out.error_message = err.what();
                out.content       = body_of(err);
                return false;
            }
            return true;
        }

        bool step_policy(exec_pipeline& state) {
            auto const& opts   = *state.opts;
            auto const& call   = *state.call;
            auto&       out    = *state.out;
            auto&       engine = ensure_engine(state);
            if (!opts.authorized) {
                if (auto denied = authorize_call(call, *state.desc, opts, engine, state.argv, context.env())) {
                    out = std::move(*denied);
                    return false;
                }
            }
            return true;
        }

        bool step_background(exec_pipeline& state) {
            auto const& opts = *state.opts;
            auto const& call = *state.call;
            auto&       out  = *state.out;
            if (!opts.background) {
                return true;
            }
            if (call.name != "cli" && call.name != "shell") {
                out.status        = tool_status::unavailable;
                out.error_message = "background execution is only available for `cli`\n";
                out.content       = out.error_message;
                return false;
            }
            std::string command;
            for (char const* key : {"COMMAND", "command"}) {
                auto const it = call.input.find(key);
                if (it != call.input.end() && it->is_string()) {
                    command = it->get<std::string>();
                    break;
                }
            }
            if (command.empty()) {
                out.status        = tool_status::invalid_arguments;
                out.error_message = "cli: a background command needs a non-empty COMMAND\n";
                out.content       = out.error_message;
                return false;
            }
            std::string workdir = context.env().working_dir.string();
            if (auto const it = call.input.find("workdir"); it != call.input.end() && it->is_string()) {
                workdir = it->get<std::string>();
            }
            std::string error;
            auto const  id = background::start(std::move(command), workdir, error);
            if (id.empty()) {
                out.status        = tool_status::internal_error;
                out.error_message = std::move(error);
                out.content       = out.error_message;
                return false;
            }
            out.status = tool_status::running;
            out.value  = {
              {"shellID", id}
            };
            out.content =
              "started background shell " + id + "; its output will arrive as a <background-result> when it finishes\n";
            return false;
        }

        bool step_execute(exec_pipeline& state) {
            auto const& opts = *state.opts;
            auto const& call = *state.call;
            auto&       out  = *state.out;
            try {
                basic_context const res = run_sub_tool(call.name, state.argv, std::nullopt, nullptr, false);
                out.content             = body_of(res);
                out.folded              = res.folded();

                if (state.desc->output_schema != nullptr && opts.validate_output) {
                    try {
                        nlohmann::json const parsed = nlohmann::json::parse(res.out());
                        if (state.desc->compiled_output_schema != nullptr) {
                            state.desc->compiled_output_schema->validate(parsed);
                        } else {
                            json_schema::Schema::parse_literal(state.desc->output_schema).validate(parsed);
                        }
                        out.value = parsed;
                    } catch (std::exception const& err) {
                        out.status         = tool_status::invalid_structured_output;
                        out.error_message  = err.what();
                        out.content       += "\n[tool output did not match its schema: ";
                        out.content       += err.what();
                        out.content       += "]\n";
                    }
                }
            } catch (usage_error const& err) {
                out.status        = tool_status::invalid_arguments;
                out.error_message = err.what();
                out.content       = body_of(err);
            } catch (tool_error const& err) {
                out.status        = is_timeout(err.what()) ? tool_status::timeout : tool_status::internal_error;
                out.error_message = err.what();
                out.content       = body_of(err);
            }
            return true;
        }

        bool step_truncate(exec_pipeline& state) {
            auto& out   = *state.out;
            out.content = truncate_content(std::move(out.content), state.opts->max_content_bytes);
            return false;
        }

        using pipeline_step = bool (*)(exec_pipeline&);

        constexpr std::array<pipeline_step, 11> kExecPipeline{
          &step_resolve,
          &step_snapshot,
          &step_availability,
          &step_capability,
          &step_authorize_agent,
          &step_remote,
          &step_argv,
          &step_policy,
          &step_background,
          &step_execute,
          &step_truncate,
        };

    } // namespace

    tool_result
    execute_tool(tool_call::call const& call, catalog_context const& ctx, tool_execute_options const& opts) {
        tool_result out;
        out.call_id = call.id;
        out.name    = call.name;

        exec_pipeline state;
        state.call = &call;
        state.ctx  = &ctx;
        state.opts = &opts;
        state.out  = &out;
        for (auto const step : kExecPipeline) {
            if (!step(state)) {
                break;
            }
        }
        return out;
    }

    tool_batch_result run_tools_in_text(std::string_view text, tool_batch_options const& opts) {
        return run_tool_calls(tool_call::extract(text), opts);
    }

    namespace {

        co_task<tool_result> execute_call_task(
          tool_call::call const&      call,
          catalog_context const&      ctx,
          tool_execute_options const& run_opts) {
            co_return execute_tool(call, ctx, run_opts);
        }

        co_task<tool_batch_result> run_tool_calls_task(std::vector<tool_call::call> calls, tool_batch_options opts) {
            tool_batch_result out;
            out.calls = std::move(calls);
            if (out.calls.empty()) {
                co_return out;
            }

            std::string dropped_note;
            if (opts.max_calls != 0 && out.calls.size() > opts.max_calls) {
                std::size_t const dropped = out.calls.size() - opts.max_calls;
                std::string       names;
                for (std::size_t index = opts.max_calls; index < out.calls.size(); ++index) {
                    names += "  - ";
                    names += tool_call::describe(out.calls.at(index));
                    names += '\n';
                }
                out.calls.resize(opts.max_calls);
                dropped_note = "[dropped " + std::to_string(dropped) + " call(s); the per-turn limit is " +
                               std::to_string(opts.max_calls) + ". Resend only these next turn:\n" + names + "]\n";
            }

            catalog_context const ctx{
              .session_id   = {},
              .workspace    = context.env().working_dir.string(),
              .prior        = &context.prior(),
              .chain        = context.ptr(),
              .ask_question = opts.ask_question ? &opts.ask_question : nullptr,
              .granted      = context.granted(),
            };

            policy::engine engine(context.env());
            if (chain_scope const* const scope = context.scope()) {
                engine.add_grants(scope->grants);
                engine.set_yes(opts.yes || scope->yes);
                engine.set_ask(scope->permission_ask);
            } else {
                engine.set_yes(opts.yes);
            }

            nlohmann::ordered_json report = nlohmann::ordered_json::array();
            std::string            blocks;

            for (auto const& call : out.calls) {
                if (opts.on_start) {
                    opts.on_start(call);
                }
                if (opts.guard) {
                    std::string reason;
                    if (!opts.guard(call, reason)) {
                        if (reason.empty()) {
                            reason = "tool call rejected by the session guard\n";
                        }
                        blocks +=
                          tool_call::format_result(call, reason, to_exit_code(tool_status::permission_denied), false);
                        out.failed_calls.push_back(call.name);
                        record(out, report, call, reason, tool_status::permission_denied);
                        if (opts.on_result) {
                            tool_result rejected;
                            rejected.content = reason;
                            rejected.status  = tool_status::permission_denied;
                            opts.on_result(call, rejected);
                        }
                        if (opts.abort_on_error) {
                            throw tool_error{to_exit_code(tool_status::permission_denied), reason, blocks};
                        }
                        continue;
                    }
                }

                tool_execute_options run_opts;
                run_opts.yes                = opts.yes;
                run_opts.engine             = &engine;
                run_opts.snapshot           = opts.snapshot;
                run_opts.authorize          = opts.authorize;
                run_opts.permission_policy  = opts.permission_policy;
                run_opts.ask                = opts.ask;
                run_opts.on_always          = opts.on_always;
                run_opts.ask_question       = opts.ask_question;
                run_opts.background         = call.input.is_object() && call.input.value("background", false);
                tool_result const res       = co_await execute_call_task(call, ctx, run_opts);
                bool const        succeeded = ok(res);
                if (opts.on_result) {
                    opts.on_result(call, res);
                }

                blocks += tool_call::format_result(call, res.content, to_exit_code(res.status), succeeded);
                record(out, report, call, res.content, res.status);
                if (!succeeded) {
                    out.failed_calls.push_back(call.name);
                    if (res.status == tool_status::permission_denied || res.status == tool_status::cancelled) {
                        throw tool_error{to_exit_code(res.status), failure_message(res), blocks};
                    }
                    if (opts.abort_on_error) {
                        throw tool_error{to_exit_code(res.status), failure_message(res), blocks};
                    }
                }
            }

            out.blocks = std::move(blocks);
            if (!dropped_note.empty()) {
                out.blocks += dropped_note;
            }
            if (opts.json) {
                out.json_report = report.dump(2) + "\n";
            }
            co_return out;
        }

    } // namespace

    tool_batch_result run_tool_calls(std::vector<tool_call::call> calls, tool_batch_options const& opts) {
        return sync_wait(run_tool_calls_task(std::move(calls), opts));
    }

} // namespace dana
