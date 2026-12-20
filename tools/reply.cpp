#include "../runtime/errors.hpp"
#include "../runtime/invoke.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_registry.hpp"

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <ostream>
#include <string>
#include <string_view>

namespace dana {

    // `.reply` is session-aware: the TUI's ACP agent exports the last
    // `.ai.*`/`.chat.*` it ran as `DANA_REPLY_ACTOR`, and this prompt forwards
    // the accumulated chain context to the matching reply variant
    // (`.ai.reply`/`.chat.reply`) so the existing conversation continues. Run
    // outside a session (or before any actor), it explains what is missing
    // instead of guessing.
    static void execute_reply(view const& v, result& r) {
        char const* const raw   = std::getenv("DANA_REPLY_ACTOR");
        std::string const actor = (raw != nullptr) ? raw : "";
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
        facts prior = prior_of(v);
        if (!prior.get(fact_keys::ai_answer)) {
            std::string answer;
            if (char const* const path = std::getenv("DANA_REPLY_ANSWER_FILE"); path != nullptr && *path != '\0') {
                std::ifstream stream(path, std::ios::binary);
                if (stream) {
                    answer.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
                }
            }
            if (answer.empty()) {
                if (char const* const raw_answer = std::getenv("DANA_REPLY_ANSWER");
                    raw_answer != nullptr && *raw_answer != '\0')
                {
                    answer = raw_answer;
                }
            }
            if (!answer.empty()) {
                prior.set(fact_keys::ai_answer, answer);
            }
        }

        view child{
          .name   = desc->name,
          .args   = v.args,
          .text   = v.text,
          .index  = v.index,
          .prior_ = &prior,
          .env_   = &env_of(v),
          .in_    = &in_of(v),
        };
        invoke_tool(*desc, child, r);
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

    DANA_TOOL({
      .name           = "reply",
      .summary        = "Reply with the last .ai.*/.chat.* used in this session.",
      .execute_fn     = &execute_reply,
      .render_help_fn = &render_help_reply,
      .role           = chain_role::sink,
      .category       = dana::tool_category::ai,
    });

} // namespace dana
