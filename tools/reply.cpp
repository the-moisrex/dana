#include "../runtime/basic_context.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/invoke.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_registry.hpp"

#include <ostream>
#include <string>
#include <string_view>

namespace dana {

    // `.reply` is session-aware: the enclosing chain scope carries the last
    // `.ai.*`/`.chat.*` actor and its previous answer, and this prompt forwards
    // the accumulated chain context to the matching reply variant
    // (`.ai.reply`/`.chat.reply`) so the existing conversation continues. Run
    // outside a session (or before any actor), it explains what is missing
    // instead of guessing.
    namespace {

        static node_task execute_reply() {
            chain_scope const* scope = context.scope();
            std::string const  actor = scope != nullptr ? scope->reply_actor : std::string{};
            if (actor.empty()) [[unlikely]] {
                throw soft_error{"reply: no .ai.* or .chat.* has run in this session yet\n"};
            }

            // Continue the last chat instead of starting a new one. An actor that is
            // already a reply variant is left alone.
            std::string resolved = actor;
            if (actor.starts_with("ai.") && actor != "ai.reply") {
                resolved = "ai.reply";
            } else if (actor.starts_with("chat.") && actor != "chat.reply") {
                resolved = "chat.reply";
            }

            auto const* desc = find_tool(resolved);
            if (desc == nullptr) {
                throw soft_error{"reply: unknown actor '" + actor + "'\n"};
            }

            // The continued chat already holds the previous answer; tell the actor
            // so it drops that prefix and sends only the newly appended text. An
            // in-chain actor (e.g. `.chat.gap … .reply`) already published the fact.
            facts prior = context.prior();
            if (!prior.get(fact_keys::ai_answer)) {
                std::string const answer = scope != nullptr ? scope->reply_answer : std::string{};
                if (!answer.empty()) {
                    prior.set(fact_keys::ai_answer, answer);
                }
            }

            basic_context
              child(desc->name, context.args(), prior, context.env(), context.input(), context.text(), context.index());
            child.set_stream(context.stream());
            child.set_scope(context.scope());
            invoke_tool(*desc, child);
            context.adopt_output(std::move(child));

            co_return;
        }

        constexpr std::string_view help_reply = R"HELP(Usage: prompt reply [ARGS...]

Continue the last `.ai.*` or `.chat.*` used in this terminal session. The
accumulated chain context is sent to that provider and its answer becomes the
new context. ARGS are forwarded to the provider unchanged.

Before any `.ai.*`/`.chat.*` has run in this terminal (or a TUI session), `.reply`
reports that there is nothing to reply to.
)HELP";
    } // namespace

    DANA_TOOL({
      .name           = "reply",
      .summary        = "Reply with the last .ai.*/.chat.* used in this session.",
      .render_help_fn = help_reply | dana::as_help,
      .step_fn        = &execute_reply,
      .role           = chain_role::sink,
      .category       = dana::tool_category::ai,
    });

} // namespace dana
