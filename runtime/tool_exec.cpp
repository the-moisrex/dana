#include "tool_exec.hpp"

#include "errors.hpp"
#include "json_schema.hpp"
#include "policy.hpp"
#include "prompt_registry.hpp"

#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::tool_exec {

    namespace {

        std::string body_of(result const& res) {
            std::string body = res.out;
            if (!res.err.empty()) {
                if (!body.empty() && !body.ends_with('\n')) {
                    body += '\n';
                }
                body += res.err;
            }
            return body;
        }

        std::string body_of(prompt_error const& err) {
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
            constexpr unsigned char continuation_mask = 0xC0U;
            constexpr unsigned char continuation_bits = 0x80U;
            if (max_bytes == 0 || content.size() <= max_bytes) {
                return content;
            }
            std::size_t cut = max_bytes;
            while (cut > 0 && (static_cast<unsigned char>(content.at(cut)) & continuation_mask) == continuation_bits) {
                --cut;
            }
            content.resize(cut);
            content += "\n[truncated: content exceeded ";
            content += std::to_string(max_bytes);
            content += " bytes]\n";
            return content;
        }

        void record(outcome&                out,
                    nlohmann::ordered_json& report,
                    tool_call::call const&  call,
                    std::string_view        body,
                    int                     exit_code,
                    bool                    succeeded) {
            out.results.push_back({
              .name      = call.name,
              .input     = call.input,
              .output    = std::string(body),
              .exit_code = exit_code,
              .ok        = succeeded,
            });
            report.push_back(nlohmann::ordered_json{
              {  "tool",  call.name},
              { "input", call.input},
              {    "ok",  succeeded},
              {  "exit",  exit_code},
              {"output",       body},
            });
        }

    } // namespace

    tool_result
    execute(view const& current, tool_call::call const& call, catalog_context const& ctx, run_options const& opts) {
        tool_result out;
        out.call_id = call.id;
        out.name    = call.name;

        // 1. Resolve the descriptor.
        prompt_descriptor const* desc = find_prompt(call.name);
        if (desc == nullptr) {
            // If the tool was advertised this turn, it disappeared mid-turn: that
            // is a stale catalog, not an unknown name.
            if (opts.snapshot != nullptr && opts.snapshot->contains(call.name)) {
                out.error         = error_kind::unavailable;
                out.error_message = "'" + call.name + "' disappeared since the catalog snapshot\n";
            } else {
                out.error         = error_kind::unknown_tool;
                out.error_message = "unknown tool '" + call.name + "'\n";
            }
            out.content   = out.error_message;
            out.exit_code = 2;
            return out;
        }

        // 1b. A tool that was advertised must still match the frozen snapshot.
        // A tool that was never advertised is not rejected here: catalog
        // omission is not authorization, so it still goes through policy.
        if (opts.snapshot != nullptr) {
            if (auto const* entry = opts.snapshot->find(call.name);
                entry != nullptr && tool_schema_fingerprint(*desc) != entry->fingerprint)
            {
                out.error         = error_kind::unavailable;
                out.error_message = "'" + call.name + "' changed since the catalog snapshot\n";
                out.content       = out.error_message;
                out.exit_code     = 2;
                return out;
            }
        }

        // 2. Availability (not authorization).
        if (desc->tool_available_fn != nullptr && !desc->tool_available_fn(ctx)) {
            out.error         = error_kind::unavailable;
            out.error_message = "'" + call.name + "' is not available in this session\n";
            out.content       = out.error_message;
            out.exit_code     = 2;
            return out;
        }

        // 2b. Agent authorization. This is the agent's own execution boundary
        // (e.g. a plan agent denying edit/write), checked before policy.
        if (opts.authorize) {
            std::string reason;
            if (!opts.authorize(call, reason)) {
                out.error         = error_kind::permission_denied;
                out.error_message = reason.empty() ? "tool call denied by the agent\n" : reason;
                out.content       = out.error_message;
                out.exit_code     = 1;
                return out;
            }
        }

        // 3. Background jobs are deferred.
        if (opts.background) {
            out.error         = error_kind::unavailable;
            out.error_message = "background tool execution is not available yet\n";
            out.content       = out.error_message;
            out.exit_code     = 2;
            return out;
        }

        // 3b. MCP-backed tools take the raw JSON input: there is no local argv
        // contract to validate, and the call runs over the connection that
        // discovered it. Authorization still happens here, before the remote
        // request, using the tool name plus its arguments as the policy subject.
        if (desc->remote_exec_fn != nullptr) {
            std::unique_ptr<policy::engine> owned_engine;
            policy::engine*                 engine = opts.engine;
            if (engine == nullptr) {
                owned_engine = std::make_unique<policy::engine>(env_of(current));
                engine       = owned_engine.get();
            }
            engine->set_yes(opts.yes);
            try {
                std::vector<std::string> const policy_argv = remote_policy_argv(call.input);
                engine->require_tool(call.name, policy_argv);
            } catch (prompt_error const& err) {
                out.error         = is_cancelled(err.what()) ? error_kind::cancelled : error_kind::permission_denied;
                out.error_message = err.what();
                out.content       = body_of(err);
                out.exit_code     = err.exit_code();
                return out;
            }
            try {
                out = desc->remote_exec_fn(call, ctx);
            } catch (prompt_error const& err) {
                out.error         = is_timeout(err.what()) ? error_kind::timeout : error_kind::internal_error;
                out.error_message = err.what();
                out.content       = body_of(err);
                out.exit_code     = err.exit_code();
            } catch (std::exception const& err) {
                out.error         = error_kind::internal_error;
                out.error_message = err.what();
                out.content       = err.what();
                out.exit_code     = 1;
            }
            out.call_id = call.id;
            out.name    = call.name;
            out.content = truncate_content(std::move(out.content), opts.max_content_bytes);
            return out;
        }

        // 4. Validate the arguments and turn them into argv.
        std::vector<std::string> argv;
        try {
            argv = tool_call::to_argv(call);
        } catch (prompt_error const& err) {
            out.error         = error_kind::invalid_arguments;
            out.error_message = err.what();
            out.content       = body_of(err);
            out.exit_code     = err.exit_code();
            return out;
        }

        // 5. Authorization. Read-only tools reach `allow` through the policy
        // engine (see `decide_tool`), not an unprotected bypass. Reuse the
        // caller's per-turn engine when given one, so approvals persist.
        std::unique_ptr<policy::engine> owned_engine;
        policy::engine*                 engine = opts.engine;
        if (engine == nullptr) {
            owned_engine = std::make_unique<policy::engine>(env_of(current));
            engine       = owned_engine.get();
        }
        engine->set_yes(opts.yes);
        try {
            engine->require_tool(call.name, argv);
        } catch (prompt_error const& err) {
            out.error         = is_cancelled(err.what()) ? error_kind::cancelled : error_kind::permission_denied;
            out.error_message = err.what();
            out.content       = body_of(err);
            out.exit_code     = err.exit_code();
            return out;
        }

        // 6. Execute in-process.
        try {
            result const res = run_sub_prompt(current, call.name, argv, std::nullopt, nullptr, false);
            out.content      = body_of(res);
            out.exit_code    = 0;

            // 7. Validate structured output when the tool declares a schema.
            if (desc->output_schema != nullptr && opts.validate_output) {
                try {
                    nlohmann::json const parsed = nlohmann::json::parse(res.out);
                    if (desc->compiled_output_schema != nullptr) {
                        desc->compiled_output_schema->validate(parsed);
                    } else {
                        json_schema::Schema::parse_literal(desc->output_schema).validate(parsed);
                    }
                    out.value = parsed;
                } catch (std::exception const& err) {
                    out.error          = error_kind::invalid_structured_output;
                    out.error_message  = err.what();
                    out.content       += "\n[tool output did not match its schema: ";
                    out.content       += err.what();
                    out.content       += "]\n";
                }
            }
        } catch (usage_error const& err) {
            out.error         = error_kind::invalid_arguments;
            out.error_message = err.what();
            out.content       = body_of(err);
            out.exit_code     = err.exit_code();
        } catch (prompt_error const& err) {
            out.error         = is_timeout(err.what()) ? error_kind::timeout : error_kind::internal_error;
            out.error_message = err.what();
            out.content       = body_of(err);
            out.exit_code     = err.exit_code();
        }

        out.content = truncate_content(std::move(out.content), opts.max_content_bytes);
        return out;
    }

    outcome run(view const& current, std::string_view text, options const& opts) {
        return run_calls(current, tool_call::extract(text), opts);
    }

    outcome run_calls(view const& current, std::vector<tool_call::call> calls, options const& opts) {
        outcome out;
        out.calls = std::move(calls);
        if (out.calls.empty()) {
            return out;
        }

        std::string dropped_note;
        if (opts.max_calls != 0 && out.calls.size() > opts.max_calls) {
            std::size_t const dropped = out.calls.size() - opts.max_calls;
            // Name the calls that did not run, so the model resends exactly those
            // instead of guessing or re-deriving the whole batch.
            std::string names;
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
          .session_id = {},
          .workspace  = env_of(current).working_dir.string(),
          .prior      = &prior_of(current),
        };

        // One engine for the whole turn: `[a]lways`/`[d]eny` answers and the
        // loaded policy files persist across the calls below.
        policy::engine engine(env_of(current));
        engine.set_yes(opts.yes);

        nlohmann::ordered_json report = nlohmann::ordered_json::array();
        std::string            blocks;

        for (auto const& call : out.calls) {
            // The session guard runs before authorization and execution.
            if (opts.guard) {
                std::string reason;
                if (!opts.guard(call, reason)) {
                    if (reason.empty()) {
                        reason = "tool call rejected by the session guard\n";
                    }
                    blocks += tool_call::format_result(call, reason, 2, false);
                    out.failed_calls.push_back(call.name);
                    record(out, report, call, reason, 2, false);
                    if (opts.abort_on_error) {
                        throw prompt_error{2, reason, blocks};
                    }
                    continue;
                }
            }

            run_options run_opts;
            run_opts.yes                = opts.yes;
            run_opts.engine             = &engine;
            run_opts.snapshot           = opts.snapshot;
            run_opts.authorize          = opts.authorize;
            tool_result const res       = execute(current, call, ctx, run_opts);
            bool const        succeeded = ok(res);

            blocks += tool_call::format_result(call, res.content, res.exit_code, succeeded);
            record(out, report, call, res.content, res.exit_code, succeeded);
            if (!succeeded) {
                out.failed_calls.push_back(call.name);
                // A deny or a cancelled approval always aborts: that is the user
                // saying no, whatever `abort_on_error` says.
                if (res.error == error_kind::permission_denied || res.error == error_kind::cancelled) {
                    throw prompt_error{res.exit_code == 0 ? 1 : res.exit_code, res.error_message, blocks};
                }
                if (opts.abort_on_error) {
                    throw prompt_error{res.exit_code == 0 ? 1 : res.exit_code, res.error_message, blocks};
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
        return out;
    }

} // namespace dana::tool_exec
