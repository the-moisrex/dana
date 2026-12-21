#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/signals.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    namespace {

        // The FILE arguments, ignoring the `--head <value>` pair and the line-number
        // flags — enough to name the files under repair as the chain's focus.
        std::vector<std::string> focus_files(text::string_views args) {
            std::vector<std::string> files;
            for (std::size_t i = 0; i < args.size(); ++i) {
                std::string_view const arg = args[i];
                // todo: --head is cosmetic; must not be here.
                if ((arg == "--head" || arg == "--input-head")) {
                    ++i;
                } else if (is_number_flag(arg) || (arg.size() > 1 && arg.front() == '-')) {
                    continue;
                } else {
                    files.emplace_back(arg);
                }
            }
            return files;
        }

        // A declaration, not an artifact: it is computed from argv alone and runs before
        // the batch forks, so `.compress` in the same batch reads the intent even
        // without a sink barrier (parallel siblings never see each other's artifacts).
        void declare_fix(declaration& d) {
            if (!prior_of(d).get(fact_keys::mode)) {
                declared_of(d).set(fact_keys::mode, signals::to_string(signals::intent::fix));
            }
            std::vector<std::string> const files = focus_files(d.args);
            if (!files.empty()) {
                declared_of(d).set(fact_keys::focus, signals::join_focus(files));
            }
        }

    } // namespace

    static void execute_fix_impl(basic_context& v) {
        auto const opts = file_options_or_throw(v);

        std::string output = R"PROMPT(Find the root problem here and propose the smallest useful fix.
Explain the issue briefly, mention any important assumptions, and provide the answer primarily as a git diff that can be applied directly.
Prefer minimal, surgical changes over broad rewrites.

)PROMPT";

        std::string error;
        auto const  sources = collect_file_args(v);
        for (auto const& file : sources.files) {
            output += embed_file_block(file, opts, v.api_mode());
        }
        warn_missing_files(error, sources.missing);

        v.out()               = std::move(output);
        v.diagnostic_buffer() = std::move(error);
    }

    static node_task execute_fix(basic_context& ctx) {
        execute_fix_impl(ctx);
        co_return;
    }

    static void render_help_fix(std::ostream& os) {
        os << file_usage_help("fix") << R"EOF(
Find the root problem here and propose the smallest useful fix.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "fix",
      .summary        = "Find the root problem here and propose the smallest useful fix.",
      .render_help_fn = &render_help_fix,
      .step_fn        = &execute_fix,
      .declare        = &declare_fix,
      .category       = dana::tool_category::code,
    });

} // namespace dana
