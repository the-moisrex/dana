// `todowrite`: a persistent task list for the agent.
//
// The tool takes a whole list (the reference replaces, never patches) and
// returns a compact summary. The list is stored in the state store under a
// workspace-scoped key, so it survives across turns and sessions. Its input is
// a nested JSON array, which the flat argv schema cannot express, so it uses the
// raw-JSON `remote_exec_fn` path like an MCP tool.

#include "../core/state.hpp"
#include "../runtime/catalog_context.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_registry.hpp"
#include "../runtime/tool_result.hpp"

#include <array>
#include <cstddef>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

namespace dana {

    namespace {

        constexpr std::string_view kTodosKeyPrefix = "todos:";

        bool valid_status(std::string_view status) {
            constexpr std::array<std::string_view, 4> statuses{"pending", "in_progress", "completed", "cancelled"};
            for (auto const candidate : statuses) {
                if (candidate == status) {
                    return true;
                }
            }
            return false;
        }

        std::string todos_key(catalog_context const& ctx) {
            return std::string(kTodosKeyPrefix) + ctx.workspace;
        }

        tool_result fail(tool_call::call const& call, tool_status kind, std::string message) {
            tool_result out;
            out.call_id       = call.id;
            out.name          = call.name;
            out.status        = kind;
            out.error_message = std::move(message);
            out.content       = out.error_message;
            return out;
        }

        tool_result execute_todos(tool_call::call const& call, catalog_context const& ctx) {
            if (!call.input.is_object()) {
                return fail(call, tool_status::invalid_arguments, "todowrite: input must be an object\n");
            }
            auto const todos = call.input.find("todos");
            if (todos == call.input.end() || !todos->is_array()) {
                return fail(call, tool_status::invalid_arguments, "todowrite: `todos` must be an array\n");
            }

            std::size_t pending     = 0;
            std::size_t in_progress = 0;
            std::size_t completed   = 0;
            std::size_t cancelled   = 0;
            std::string summary;

            for (auto const& item : *todos) {
                if (!item.is_object()) {
                    return fail(call, tool_status::invalid_arguments, "todowrite: every todo must be an object\n");
                }
                auto const content = item.find("content");
                auto const status  = item.find("status");
                if (content == item.end() || !content->is_string() || content->get<std::string>().empty()) {
                    return fail(call,
                                tool_status::invalid_arguments,
                                "todowrite: every todo needs a non-empty `content`\n");
                }
                if (status == item.end() || !status->is_string() || !valid_status(status->get<std::string>())) {
                    return fail(call,
                                tool_status::invalid_arguments,
                                "todowrite: `status` must be pending, in_progress, completed or cancelled\n");
                }
                std::string const state = status->get<std::string>();
                if (state == "pending") {
                    ++pending;
                } else if (state == "in_progress") {
                    ++in_progress;
                } else if (state == "completed") {
                    ++completed;
                } else {
                    ++cancelled;
                }
                summary += "- [";
                summary += state;
                summary += "] ";
                summary += content->get<std::string>();
                summary += '\n';
            }

            std::string const key = todos_key(ctx);
            std::string       error;
            if (!state::kv_set(key, call.input.dump(), error)) {
                return fail(call,
                            tool_status::internal_error,
                            "todowrite: could not persist the list: " + error + "\n");
            }

            tool_result out;
            out.call_id = call.id;
            out.name    = call.name;
            out.value   = call.input;
            out.content =
              "Updated todo list (" + std::to_string(todos->size()) + " item(s): " + std::to_string(pending) +
              " pending, " + std::to_string(in_progress) + " in progress, " + std::to_string(completed) +
              " completed, " + std::to_string(cancelled) + " cancelled)\n";
            if (!summary.empty()) {
                out.content += summary;
            }
            return out;
        }

        // The registry requires every static prompt to have a chain executor.
        // `todowrite` is tool-only: the raw-JSON `remote_exec_fn` above is the
        // real path, and a bare chain invocation just explains the contract.
        void execute_todos_prompt_impl(basic_context& v) {
            v.out() = "todowrite is a tool: pass a JSON `todos` array through the tool-call interface.\n";
        }

        static node_task execute_todos_prompt(basic_context& ctx) {
            execute_todos_prompt_impl(ctx);
            co_return;
        }

    } // namespace

    namespace {
        std::string todo_guidance(catalog_context const& /*ctx*/) {
            return "- For a multi-step task, keep a short todo list and update it as you go.\n";
        }
    } // namespace

    // NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
    DANA_TOOL({
      .name              = "todowrite",
      .summary           = "Replace the session's todo list and get a compact summary back.",
      .tool_summary      = "Replace the session's todo list and get a compact summary back.",
      .step_fn           = &execute_todos_prompt,
      .role              = chain_role::sink,
      .permission_action = "todowrite",
      .guidance_fn       = &todo_guidance,
      .remote_input_schema_json =
        R"({"type":"object","properties":{"todos":{"type":"array","items":{"type":"object","properties":{"content":{"type":"string"},"status":{"type":"string","enum":["pending","in_progress","completed","cancelled"]}},"required":["content","status"],"additionalProperties":false}}},"required":["todos"],"additionalProperties":false})",
      .remote_exec_fn = &execute_todos,
      .category       = dana::tool_category::core,
      .required       = access::todo,
    });

} // namespace dana
