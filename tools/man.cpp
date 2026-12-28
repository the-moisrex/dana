#include "../core/process.hpp"
#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <sstream>
#include <string>
#include <vector>

namespace dana {

    constexpr std::string_view help_man = R"HELP(Usage: prompt man [--head N] <page>...
       some-input | prompt man [--head N] <page>...

Fetches the manual page for the given command(s) and appends it as a Markdown code block.
This is essentially a shorthand for `prompt cli man -P cat <page>`.

Options:
  --head N   Keep only the first N lines of the man page output
)HELP";

    namespace {

        static node_task execute_man() {
            auto const head_lines = head_lines_or_throw();

            auto pages = positional_args();

            if (pages.empty()) {
                std::string const help_os = std::string(help_man);
                throw soft_error{"prompt man: no manual page provided\n" + help_os};
            }

            std::string man_pages;
            for (std::size_t i = 0; i < pages.size(); ++i) {
                if (i != 0U) {
                    man_pages += ' ';
                }
                man_pages += pages[i];
            }

            // man.sh: man -P cat "${ARGS[@]}" 2>&1 — stderr is folded into the capture
            // so a missing page still reports its own error inside the code block.
            std::vector<std::string> storage = {"bash", "-c", "man -P cat \"$@\" 2>&1", "man"};
            for (auto const& page : pages) {
                storage.push_back(page);
            }

            auto const result = dana::process::run_command(storage);

            std::string output;
            output += std::format("Manual page for `{}`:\n\n", man_pages);
            if (result.exit_code != 0) {
                output += std::format("(Exited with status: {})\n\n", std::to_string(result.exit_code));
            }
            output               += "```text\n";
            std::string stripped  = result.stdout_data;
            while (!stripped.empty() && stripped.back() == '\n') {
                stripped.pop_back();
            }
            if (!stripped.empty()) {
                output += trim_context_nl(result.stdout_data, head_lines);
            }
            output += "\n```\n\n";

            co_yield output;
        }
    } // namespace

    std::string man_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args, {"--head"});
        if (!operand.empty()) {
            return "Man page " + std::string(operand);
        }
        return "Man page";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "man",
      .summary        = "Fetches the manual page for the given command(s) and appends it as a Markdown code "
                        "block. This is essentially a shorthand for `prompt cli man -P cat <page>`.",
      .render_help_fn = help_man | dana::as_help,
      .step_fn        = &execute_man,
      .title_fn       = &man_title,
      .category       = dana::tool_category::code,
    });

} // namespace dana
