#include "agent.hpp"
#include "loop.hpp"
#include "request.hpp"

#include <utility>

namespace dana::agents {

    // The default agent: one provider turn, no instructions, no tools, no loop.
    // This is the plain `.ai.<provider>` sink unified into the agent model so
    // every turn records an agent.
    // NOLINTNEXTLINE(misc-use-internal-linkage)
    class plain_agent final : public agent {
      public:
        agent_info info() const override {
            return {.name = "plain", .description = "One turn, no tools"};
        }

        // NOLINTNEXTLINE(cppcoreguidelines-avoid-reference-coroutine-parameters)
        task<agent_result> run(agent_request& request) override {
            loop_spec spec;
            spec.tools.set_only({});
            spec.single_turn = true;
            co_return run_agent_loop(request, std::move(spec));
        }
    };

} // namespace dana::agents

// NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp, fuchsia-statically-constructed-objects)
DANA_AGENT("plain", "One turn, no tools", ::dana::agents::plain_agent)
