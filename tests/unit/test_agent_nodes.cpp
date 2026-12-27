// Agent nodes are ordinary node functions: a node owns its own multi-phase
// loop, `subagent` runs the same node through a call-local context, and an
// agent node at the end of a chain returns cleanly when its cursor is past end.

#include "../../agents/agent_flags.hpp"
#include "../../agents/naming.hpp"
#include "../../agents/nodes.hpp"
#include "../../ai/providers/registry.hpp"
#include "../../runtime/basic_context.hpp"
#include "../../runtime/catalog_context.hpp"
#include "../../runtime/co_task.hpp"
#include "../../runtime/errors.hpp"
#include "../../runtime/facts.hpp"
#include "../../runtime/invoke.hpp"
#include "../../runtime/stage.hpp"
#include "../../runtime/tool_call.hpp"
#include "../../runtime/tool_registry.hpp"
#include "../../runtime/tool_result.hpp"

#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

    using dana::context;

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    void check_equal(std::string_view actual, std::string_view expected, std::string_view what) {
        if (actual != expected) {
            std::cerr << "FAIL: " << what << "\n  expected: " << expected << "\n  actual:   " << actual << '\n';
            ++failures;
        }
    }

    void check_contains(std::string_view actual, std::string_view needle, std::string_view what) {
        if (!actual.contains(needle)) {
            std::cerr << "FAIL: " << what << "\n  missing: " << needle << "\n  actual:  " << actual << '\n';
            ++failures;
        }
    }

    dana::co_task<int> phase_value() {
        co_return 42;
    }

    // A custom two-phase node: phase 1 yields, awaits a task, phase 2 replaces
    // the chain context and yields again. No loop engine is involved.
    dana::node_task two_phase_node() {
        context.emit("phase1|");
        int const value = co_await phase_value();
        context.emit(std::to_string(value));
        context.replace_context("phase2-context\n");
        co_yield "|phase2";
        co_await context.next(); // past-end is a defined no-op
        context.emit("|done");
    }

    struct fake_conversation final : dana::ai::conversation {
        explicit fake_conversation(std::string* last_prompt)
          : dana::ai::conversation(dana::ai::session::match{}, "test-model", dana::ai::open_options{}),
            last_prompt_(last_prompt) {}

        void send(std::string_view prompt, dana::text::string_views, dana::ai::event_sink const& sink) override {
            if (last_prompt_ != nullptr) {
                *last_prompt_ = std::string(prompt);
            }
            sink(dana::ai::text("subagent ok"));
            sink(dana::ai::done());
        }

        std::string* last_prompt_;
    };

    struct fake_provider final : dana::ai::provider {
        fake_provider() {
            description.name                = "mock";
            description.label               = "Mock";
            description.origin              = "http://mock.invalid";
            description.default_model       = "test-model";
            description.models              = {"test-model"};
            description.needs_session       = false;
            description.api                 = true;
            description.native_tools        = false;
            description.recordable          = false;
            description.prompt_file_upload  = false;
            description.auto_attach_by_size = false;
        }

        [[nodiscard]] dana::ai::provider_info const& info() const override {
            return description;
        }

        std::unique_ptr<dana::ai::conversation>
        open(dana::ai::session::match const&, std::string_view, dana::ai::open_options const&) override {
            return std::make_unique<fake_conversation>(&last_prompt);
        }

        dana::ai::provider_info description;
        std::string             last_prompt;
    };

    struct scripted_conversation final : dana::ai::conversation {
        scripted_conversation(int* sends, std::vector<std::string>* prompts)
          : dana::ai::conversation(dana::ai::session::match{}, "test-model", dana::ai::open_options{}),
            sends_(sends),
            prompts_(prompts) {}

        void send(std::string_view prompt, dana::text::string_views, dana::ai::event_sink const& sink) override {
            prompts_->emplace_back(prompt);
            ++*sends_;
            if (*sends_ == 1) {
                sink(dana::ai::text(R"({"tool": "cli", "input": {"command": "echo agent-tool-ok"}})"));
            } else {
                sink(dana::ai::text("tool done"));
            }
            sink(dana::ai::done());
        }

        int*                      sends_;
        std::vector<std::string>* prompts_;
    };

    struct scripted_provider final : dana::ai::provider {
        scripted_provider() {
            description.name                = "mocktools";
            description.label               = "Mock tools";
            description.origin              = "http://mock.invalid";
            description.default_model       = "test-model";
            description.models              = {"test-model"};
            description.needs_session       = false;
            description.api                 = true;
            description.native_tools        = false;
            description.recordable          = false;
            description.prompt_file_upload  = false;
            description.auto_attach_by_size = false;
        }

        [[nodiscard]] dana::ai::provider_info const& info() const override {
            return description;
        }

        std::unique_ptr<dana::ai::conversation>
        open(dana::ai::session::match const&, std::string_view, dana::ai::open_options const&) override {
            return std::make_unique<scripted_conversation>(&sends, &prompts);
        }

        dana::ai::provider_info  description;
        int                      sends = 0;
        std::vector<std::string> prompts;
    };

    struct fixture {
        dana::facts        prior;
        dana::environment  env;
        dana::stdin_source in;
        dana::chain_state  chain;

        dana::basic_context make_context(
          std::string_view                     name,
          std::vector<std::string_view> const& args,
          std::string_view                     text,
          dana::invocation_options const&      options = {}) {
            return {name,
                    dana::text::string_views(args),
                    prior,
                    env,
                    in,
                    text,
                    0,
                    {},
                    &chain,
                    std::nullopt,
                    dana::access::all,
                    false,
                    options};
        }
    };

    void test_custom_two_phase_node() {
        fixture                             f;
        std::vector<std::string_view> const args;
        dana::chain_cursor                  cursor;
        cursor.index = 0;
        cursor.end   = 0;
        dana::tool_descriptor const desc{
          .name                     = "custom",
          .summary                  = {},
          .tool_summary             = {},
          .step_fn                  = &two_phase_node,
          .permission_action        = {},
          .input                    = std::nullopt,
          .remote_input_schema_json = {},
        };
        auto ctx = f.make_context("custom", args, "seed\n", dana::invocation_options{.cursor = &cursor, .cancel = {}});
        dana::invoke_tool(desc, ctx);
        check_equal(ctx.out(), "phase1|42|phase2|done", "two-phase node runs both phases in order");
        check_equal(f.chain.text, "phase2-context\n", "phase 2 replaces the chain context");
    }

    void test_subagent_call_local_context(fake_provider const& provider) {
        fixture f;
        f.prior.set(dana::fact_keys::ai_provider, "mock");
        std::vector<std::string_view> const args;
        auto                                ctx = f.make_context("test", args, "parent context\n");
        dana::catalog_context const         catalog{
          .session_id = {},
          .workspace  = "/tmp",
          .prior      = &f.prior,
          .chain      = &ctx,
          .granted    = dana::access::all,
        };
        auto const* subagent = dana::find_tool("subagent");
        check(subagent != nullptr && subagent->remote_exec_fn != nullptr, "subagent remote executor is registered");
        if (subagent == nullptr || subagent->remote_exec_fn == nullptr) {
            return;
        }

        dana::tool_call::call call;
        call.name  = "subagent";
        call.input = {
          { "agent",  "plain"},
          {"prompt", "say hi"},
        };
        dana::dynamic_scope const scope{ctx};
        auto const                result = subagent->remote_exec_fn(call, catalog);
        check(result.status == dana::tool_status::ok, "subagent runs the plain node successfully");
        check_equal(result.content, "subagent ok", "subagent returns the child node output");
        check(result.value.has_value() && result.value->is_object() && result.value->value("agent", "") == "plain",
              "subagent reports the child agent");
        check_contains(provider.last_prompt, "say hi", "subagent passes the task to the child node");

        dana::tool_call::call unknown;
        unknown.name  = "subagent";
        unknown.input = {
          { "agent", "does-not-exist"},
          {"prompt",         "say hi"},
        };
        auto const bad = subagent->remote_exec_fn(unknown, catalog);
        check(bad.status == dana::tool_status::invalid_arguments, "subagent rejects an unknown agent");
    }

    void test_print_prompt_node() {
        fixture                             f;
        std::vector<std::string_view> const args  = {"--provider", "mock", "--print-prompt"};
        auto const*                         plain = dana::find_tool("ai.plain");
        check(plain != nullptr, "ai.plain descriptor points at a node function");
        if (plain == nullptr) {
            return;
        }
        auto ctx = f.make_context("ai.plain", args, "hello prompt\n");
        dana::invoke_tool(*plain, ctx);
        check_equal(ctx.out(), "hello prompt\n", "plain --print-prompt prints the task");

        fixture     pf;
        auto const* plan = dana::find_tool("ai.plan");
        check(plan != nullptr, "ai.plan descriptor points at a node function");
        if (plan == nullptr) {
            return;
        }
        auto plan_ctx = pf.make_context("ai.plan", args, "plan this\n");
        dana::invoke_tool(*plan, plan_ctx);
        check_contains(plan_ctx.out(), "PLAN MODE", "plan --print-prompt carries the plan instructions");
        check_contains(plan_ctx.out(), "plan this", "plan --print-prompt carries the task");
    }

    void test_parse_agent_defaults() {
        fixture f;
        {
            auto                      ai_ctx = f.make_context("ai.mock", {}, "x\n");
            dana::dynamic_scope const scope{ai_ctx};
            auto const                flags = dana::agents::parse_agent_flags();
            check_equal(flags.agent, "build", "a bare .ai provider defaults to build");
            check_equal(flags.provider, "mock", "a bare .ai provider keeps its provider");
        }
        {
            auto                      chat_ctx = f.make_context("chat.mock", {}, "x\n");
            dana::dynamic_scope const scope{chat_ctx};
            auto const                flags = dana::agents::parse_agent_flags();
            check_equal(flags.agent, "plain", "a bare .chat provider defaults to plain");
        }
        {
            std::vector<std::string_view> const args = {"--agent", "plan"};
            auto                                ctx  = f.make_context("ai.mock", args, "x\n");
            dana::dynamic_scope const           scope{ctx};
            bool                                threw = false;
            try {
                (void) dana::agents::parse_agent_flags();
            } catch (dana::usage_error const&) {
                threw = true;
            }
            check(threw, "--agent is rejected");
        }
    }

    void test_end_of_chain_agent_trace(fake_provider const& provider) {
        fixture f;
        f.chain.text = "hello\n";
        f.prior.set(dana::fact_keys::ai_provider, "mock");

        auto const* note_desc  = dana::find_tool("note");
        auto const* plain_desc = dana::find_tool("ai.plain");
        check(note_desc != nullptr && plain_desc != nullptr, "note and ai.plain descriptors exist");
        if (note_desc == nullptr || plain_desc == nullptr) {
            return;
        }
        std::vector<dana::tool_descriptor const*> plan{note_desc, plain_desc};
        dana::chain_cursor                        cursor;
        cursor.plan  = plan;
        cursor.index = 1; // note is already running; ai.plain is next
        cursor.end   = plan.size();

        std::vector<std::string_view> note_args  = {"hello"};
        std::vector<std::string_view> plain_args = {"--provider", "mock"};
        cursor.run_step                          = [&](std::size_t const index) {
            dana::chain_state const& live = f.chain;
            std::string const        text = live.text;
            auto                     ctx =
              index == 0
                ? f.make_context("note", note_args, text, dana::invocation_options{.cursor = &cursor, .cancel = {}})
                : f.make_context("ai.plain",
                                 plain_args,
                                 text,
                                 dana::invocation_options{.cursor = &cursor, .cancel = {}});
            dana::invoke_tool(*plan[index], ctx);
            if (!ctx.out().empty()) {
                f.chain.text = ctx.out();
            }
            f.prior.merge(ctx.published(), true);
        };

        auto first =
          f.make_context("note", note_args, f.chain.text, dana::invocation_options{.cursor = &cursor, .cancel = {}});
        dana::invoke_tool(*note_desc, first);
        check_equal(first.out(), "\nhello\n\n", "note produces the chain context");
        check(cursor.index == 2, "note's next() ran the trailing agent node");
        check_contains(provider.last_prompt, "hello", "the agent node receives the note context");
        check_equal(f.chain.text, "subagent ok", "the agent answer becomes the chain context");
        check(f.prior.get(dana::fact_keys::agent) == std::optional<std::string_view>{"plain"},
              "the agent node publishes its name");
        check(f.prior.get(dana::fact_keys::ai_provider) == std::optional<std::string_view>{"mock"},
              "the agent node publishes its provider");
    }

    void test_build_tool_execution_under_agent_view(scripted_provider& provider) {
        fixture                             f;
        std::vector<std::string_view> const args  = {"--provider", "mocktools", "--yes"};
        auto const*                         build = dana::find_tool("ai.build");
        check(build != nullptr, "ai.build descriptor exists");
        if (build == nullptr) {
            return;
        }
        provider.sends = 0;
        provider.prompts.clear();
        auto ctx = f.make_context("ai.build", args, "run the tool\n");
        dana::invoke_tool(*build, ctx);
        check_equal(ctx.out(), "tool done", "build returns the final answer");
        check_contains(ctx.err(), "cli echo agent-tool-ok", "tool UI output goes to the original context");
        check(provider.prompts.size() == 2, "build runs a second turn after the tool call");
        if (provider.prompts.size() == 2) {
            check_contains(provider.prompts[1], "agent-tool-ok", "the tool result feeds back to the model");
        }
    }

} // namespace

int main() {
    auto                 provider_owner = std::make_unique<fake_provider>();
    fake_provider const* provider       = provider_owner.get();
    dana::ai::register_provider(std::move(provider_owner));
    auto               scripted_owner = std::make_unique<scripted_provider>();
    scripted_provider* scripted       = scripted_owner.get();
    dana::ai::register_provider(std::move(scripted_owner));
    dana::agents::register_agent_prompts();

    test_custom_two_phase_node();
    test_subagent_call_local_context(*provider);
    test_print_prompt_node();
    test_parse_agent_defaults();
    test_end_of_chain_agent_trace(*provider);
    test_build_tool_execution_under_agent_view(*scripted);

    if (failures != 0) {
        std::cerr << failures << " agent node test(s) failed\n";
        return 1;
    }
    std::cout << "agent node tests passed\n";
    return 0;
}
