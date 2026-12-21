// `subagent`: run another agent on a self-contained task and return its answer.
//
// The child runs through the same prompt registry as a top-level `.ai.<agent>`
// call, so it gets its own provider session, tool loop and permission gate. It
// runs synchronously for now: the parent waits for the result, which keeps the
// transcript deterministic and avoids a background job supervisor. The `agent`
// field selects a registered agent; `general` and `explore` are the intended
// targets, and both exclude this tool so a child cannot recurse without bound.

#include "../agents/nodes.hpp"
#include "../ai/providers/registry.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/catalog_context.hpp"
#include "../runtime/co_task.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/invoke.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_registry.hpp"
#include "../runtime/tool_result.hpp"

#include <cstddef>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana {

    namespace {

        // Child runs are synchronous, so a thread-local depth counter is enough
        // to stop unbounded nesting. The target exposes this as a configurable
        // limit; keep a conservative default until a setting exists.
        constexpr int kMaxSubagentDepth   = 3;
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables) — per-thread depth counter.
        thread_local int g_subagent_depth = 0;

        struct depth_guard {
            depth_guard() {
                ++g_subagent_depth;
            }

            ~depth_guard() {
                --g_subagent_depth;
            }

            depth_guard(depth_guard const&)            = delete;
            depth_guard& operator=(depth_guard const&) = delete;
            depth_guard(depth_guard&&)                 = delete;
            depth_guard& operator=(depth_guard&&)      = delete;
        };

        // The tool hides itself once the nesting cap is reached, so the catalog
        // and the executor agree instead of failing the call late.
        bool subagent_available(catalog_context const& /*ctx*/) {
            return g_subagent_depth < kMaxSubagentDepth;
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

        std::string string_field(nlohmann::json const& input, std::string_view key) {
            auto const it = input.find(std::string(key));
            if (it == input.end() || !it->is_string()) {
                return {};
            }
            return it->get<std::string>();
        }

        tool_result execute_subagent(tool_call::call const& call, catalog_context const& ctx) {
            if (!call.input.is_object()) {
                return fail(call, tool_status::invalid_arguments, "subagent: input must be an object\n");
            }
            std::string const agent = string_field(call.input, "agent");
            std::string const task  = string_field(call.input, "prompt");
            if (agent.empty()) {
                return fail(call, tool_status::invalid_arguments, "subagent: `agent` must be a non-empty string\n");
            }
            if (task.empty()) {
                return fail(call, tool_status::invalid_arguments, "subagent: `prompt` must be a non-empty string\n");
            }
            auto const* const child_agent = agents::find_agent_node(agent);
            if (child_agent == nullptr) {
                return fail(call, tool_status::invalid_arguments, "subagent: unknown agent '" + agent + "'\n");
            }
            if (g_subagent_depth >= kMaxSubagentDepth) {
                return fail(call,
                            tool_status::permission_denied,
                            "subagent: depth limit reached (" + std::to_string(kMaxSubagentDepth) + ")\n");
            }
            if (ctx.chain == nullptr) {
                return fail(call, tool_status::unavailable, "subagent: no chain context to run the child under\n");
            }

            std::vector<std::string> args;
            args.emplace_back("--agent");
            args.push_back(agent);
            if (auto const provider = ctx.prior != nullptr ? ctx.prior->get(fact_keys::ai_provider) : std::nullopt;
                provider && !provider->empty())
            {
                args.emplace_back("--provider");
                args.emplace_back(*provider);
            }
            if (auto const model = string_field(call.input, "model"); !model.empty()) {
                args.emplace_back("--model");
                args.push_back(model);
            }

            std::vector<std::string_view> views;
            views.reserve(args.size());
            for (auto const& arg : args) {
                views.emplace_back(arg);
            }
            std::string const  name_storage = "ai." + agent;
            facts              prior        = ctx.prior != nullptr ? *ctx.prior : facts{};
            stdin_source       in;
            chain_cursor       exhausted;
            invocation_options options;
            options.cursor = &exhausted;
            basic_context child(
              name_storage,
              text::string_views(views),
              prior,
              ctx.chain->env(),
              in,
              task,
              0,
              {},
              nullptr,
              std::nullopt,
              ctx.chain->granted(),
              ctx.chain->api_mode(),
              options);
            depth_guard const guard;
            try {
                auto const* const desc = find_tool(name_storage);
                if (desc == nullptr) {
                    throw tool_error{3, "prompt: prompt '" + name_storage + "' not found\n"};
                }
                if (!covers(ctx.chain->granted(), desc->required)) {
                    access const missing = desc->required & ~ctx.chain->granted();
                    throw tool_error{
                      to_exit_code(tool_status::permission_denied),
                      "prompt: '" + name_storage + "' requires capability '" + to_string(desc->required) +
                        "' (missing capability: " + to_string(missing) + ")\n"};
                }
                invoke_tool(*desc, child);
                tool_result out;
                out.call_id = call.id;
                out.name    = call.name;
                out.value   = {
                  { "agent",       agent},
                  {"status", "completed"},
                  {"output", child.out()}
                };
                out.content = child.out();
                return out;
            } catch (tool_error const& err) {
                return fail(call, tool_status::internal_error, std::string{"subagent: "} + err.what());
            } catch (std::exception const& err) {
                return fail(call, tool_status::internal_error, std::string{"subagent: "} + err.what());
            }
        }

        void execute_subagent_prompt_impl(basic_context& v) {
            v.out() = "subagent is a tool: pass a JSON `agent` and `prompt` through the tool-call interface.\n";
        }

        static node_task execute_subagent_prompt(basic_context& ctx) {
            execute_subagent_prompt_impl(ctx);
            co_return;
        }

    } // namespace

    // NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
    DANA_TOOL({
      .name              = "subagent",
      .summary           = "Run another agent on a self-contained task and return its answer.",
      .tool_summary      = "Run another agent on a self-contained task and return its answer.",
      .step_fn           = &execute_subagent_prompt,
      .role              = chain_role::sink,
      .permission_action = "subagent",
      .tool_available_fn = &subagent_available,
      .remote_input_schema_json =
        R"({"type":"object","properties":{"agent":{"type":"string","description":"A registered agent name, e.g. build or explore."},"description":{"type":"string","description":"A short label for the task."},"prompt":{"type":"string","description":"The self-contained task for the child."},"model":{"type":"string","description":"Optional model override."}},"required":["agent","description","prompt"],"additionalProperties":false})",
      .remote_exec_fn = &execute_subagent,
      .category       = dana::tool_category::core,
      .required       = access::subagent,
    });

} // namespace dana
