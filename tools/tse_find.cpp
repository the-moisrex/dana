#include "../runtime/tool_registry.hpp"
#include "tse_find_impl.hpp"

namespace dana {

    static void execute_tse_find_entry_impl(basic_context& v) {
        execute_tse_find_impl(v);
    }

    static node_task execute_tse_find(basic_context& ctx) {
        execute_tse_find_entry_impl(ctx);
        co_return;
    }

    static void render_help_tse_find(std::ostream& os) {
        render_help_tse_find_impl(os);
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name = "tse.find",
      .summary =
        "Turn a plain-language market request (\"what to buy tomorrow\", \"oversold stocks with heavy volume\", "
        "\"undervalued banks\") into a `prompt .tse.find` screening command for the Tehran Stock Exchange, or review "
        "a screen "
        "that already ran: pass a saved `.tse` snapshot, `tse.find` flags to run now, or pipe saved `tse.find` "
        "output "
        "(tse/json/jsonl/table) and the AI ranks the matches with the real numbers and suggests deep-dive prompts. "
        "Chat mode (default) makes the AI emit exactly one command it cannot run itself; agentic mode makes it "
        "execute the command and relax filters until the screen returns matches.",
      .render_help_fn = &render_help_tse_find,
      .step_fn        = &execute_tse_find,
      .category       = dana::tool_category::tse,
    });

} // namespace dana
