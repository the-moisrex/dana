#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/signals.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    namespace {

        // The FILE arguments, ignoring the `--head <value>` pair and the line-number
        // flags — enough to name the files under review as the chain's focus.
        std::vector<std::string> focus_files(text::string_views args) {
            std::vector<std::string> files;
            for (std::size_t i = 0; i < args.size(); ++i) {
                std::string_view const arg = args[i];
                if (arg == "--head") {
                    ++i;
                } else if (is_number_flag(arg) || (arg.size() > 1 && arg.front() == '-')) {
                    continue;
                } else {
                    files.emplace_back(arg);
                }
            }
            return files;
        }

        // A declaration, not an artifact: computed from argv alone and published before
        // the batch forks, so a sibling `.compress` in the same batch reads the intent
        // even without a sink barrier.
        void declare_regression(declaration& d) {
            if (!prior_of(d).get(fact_keys::mode)) {
                declared_of(d).set(fact_keys::mode, signals::to_string(signals::intent::review));
            }
            std::vector<std::string> const files = focus_files(d.args);
            if (!files.empty()) {
                declared_of(d).set(fact_keys::focus, signals::join_focus(files));
            }
        }

    } // namespace

    static void execute_regression_impl(basic_context& v) {
        auto opts = file_options_or_throw(v);

        std::string output = R"PROMPT(Find regressions likely introduced by these changes.
Focus on behavioral changes that could break existing behavior: altered output, changed error handling, shifted edge-case handling, broken invariants, or removed guarantees.
For each suspected regression, state the concrete before/after behavior and the scenario that would reveal it.
Prefer high-signal findings over speculation; say plainly when no likely regression is visible.

)PROMPT";

        if (v.input().piped()) {
            output += embed_stdin(v.input().text(), opts.head_lines);
            v.input().spend();
        }

        std::string error;
        auto        sources = collect_file_args(v);
        for (auto const& file : sources.files) {
            output += embed_file_block(file, opts, v.api_mode());
        }
        warn_missing_files(error, sources.missing);

        v.out()               = std::move(output);
        v.diagnostic_buffer() = std::move(error);
    }

    static node_task execute_regression(basic_context& ctx) {
        execute_regression_impl(ctx);
        co_return;
    }

    static void render_help_regression(std::ostream& os) {
        os << file_usage_help("regression") << R"EOF(
Find regressions likely introduced by these changes.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "regression",
      .summary        = "Find regressions likely introduced by these changes.",
      .render_help_fn = &render_help_regression,
      .step_fn        = &execute_regression,
      .declare        = &declare_regression,
      .category       = dana::tool_category::code,
    });

} // namespace dana
