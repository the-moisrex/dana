#include "agent.hpp"
#include "bridge.hpp"

#include <string>

namespace dana::agents {

    // The default agent: one provider turn, no instructions, no tools, no loop.
    // This is the plain `.ai.<provider>` sink unified into the agent model so
    // every turn records an agent.
    // NOLINTNEXTLINE(misc-use-internal-linkage)
    class plain_agent final : public agent {
      public:
        agent_info info() const override {
            return {.name = "plain", .description = "One turn, no tools", .color = "#a9b1d6"};
        }

        task<agent_result> run(agent_context& ctx) override {
            auto result = ctx.transport().send(ctx.input());
            ctx.transport().save();

            agent_result out;
            out.answer  = result.answer;
            out.context = result.answer;
            out.turns   = 1;
            out.status  = result.status;
            co_return out;
        }
    };

} // namespace dana::agents

// NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp, fuchsia-statically-constructed-objects)
DANA_AGENT("plain", "One turn, no tools", "#a9b1d6", ::dana::agents::plain_agent)
