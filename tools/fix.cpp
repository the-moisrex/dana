#include "../runtime/facts.hpp"
#include "../runtime/signals.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

namespace dana {

    namespace {
        void declare_fix(declaration& decl) {
            if (!prior_of(decl).get(fact_keys::mode)) {
                declared_of(decl).set(fact_keys::mode, signals::to_string(signals::intent::fix));
            }
        }

        std::string fix_title(tool_title_context const& ctx) {
            auto const operand = first_title_operand(ctx.args, {"--head"});
            if (!operand.empty()) {
                return "Fix " + std::string(operand);
            }
            return "Fix";
        }
    } // namespace

    constexpr std::string_view prompt = R"PROMPT(Find the root problem here and propose the smallest useful fix.
Explain the issue briefly, mention any important assumptions, and provide the answer primarily as a git diff that can be applied directly.
Prefer minimal, surgical changes over broad rewrites.

)PROMPT";

    constexpr std::string_view summary =
      R"PROMPT(Find the root problem here and propose the smallest useful fix.)PROMPT";

    DANA_TOOL({
      .name           = "fix",
      .summary        = summary,
      .render_help_fn = summary | dana::as_help,
      .step_fn        = prompt | dana::as_prompt,
      .declare        = &declare_fix,
      .title_fn       = &fix_title,
      .category       = dana::tool_category::code,
    });

} // namespace dana
