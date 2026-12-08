#include "../runtime/errors.hpp"
#include "../runtime/prompt_registry.hpp"
#include "../runtime/stage.hpp"

#include <cstdlib>
#include <ostream>
#include <string>
#include <string_view>

namespace dana {

    // `.reply` is session-aware: the TUI's ACP agent exports the last
    // `.ai.*`/`.chat.*` it ran as `DANA_REPLY_ACTOR`, and this prompt forwards
    // the accumulated chain context to that same actor. Run outside a session
    // (or before any actor), it explains what is missing instead of guessing.
    static void execute_reply(view const& v, result& r) {
        char const* const raw   = std::getenv("DANA_REPLY_ACTOR");
        std::string const actor = (raw != nullptr) ? raw : "";
        if (actor.empty()) [[unlikely]] {
            throw soft_error{"reply: no .ai.* or .chat.* has run in this session yet\n"};
        }

        auto const* desc = find_prompt(actor);
        if (desc == nullptr) {
            throw soft_error{"reply: unknown actor '" + actor + "'\n"};
        }

        view child{
          .name  = desc->name,
          .args  = v.args,
          .text  = v.text,
          .index = v.index,
          .prior = v.prior,
          .env   = v.env,
          .in    = v.in,
        };
        desc->execute_fn(child, r);
    }

    static void render_help_reply(std::ostream& os) {
        os << R"EOF(Usage: prompt reply [ARGS...]

Continue the last `.ai.*` or `.chat.*` used in this TUI session. The
accumulated chain context is sent to that provider and its answer becomes the
new context. ARGS are forwarded to the provider unchanged.

Outside a TUI session (or before any `.ai.*`/`.chat.*` has run), `.reply`
reports that there is nothing to reply to.
)EOF";
    }

    DANA_PROMPT({
      .name           = "reply",
      .summary        = "Reply with the last .ai.*/.chat.* used in this session.",
      .execute_fn     = &execute_reply,
      .render_help_fn = &render_help_reply,
      .role           = chain_role::sink,
    });

} // namespace dana
