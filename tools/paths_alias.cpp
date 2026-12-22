#include "../runtime/alias.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <filesystem>
#include <ostream>
#include <string>
#include <string_view>

namespace dana {

    namespace {

        // `.paths.hide [PATH…]`: a silent transform sink. It rewrites the accumulated
        // context in place (so nothing is printed or copied) and publishes the mapping
        // for every later `.ai.*` sink.
        node_task execute_paths_hide() {
            alias::table table = alias::for_environment(context.env());
            if (auto const prior = context.prior().get(fact_keys::path_alias)) {
                if (auto const decoded = alias::decode(*prior)) {
                    for (auto const& item : decoded->entries()) {
                        table.add(item.real, item.shown);
                    }
                }
            }

            for (std::string_view const arg : context.args()) {
                if (!arg.empty() && arg.front() == '-') {
                    throw usage_error{"prompt paths.hide: unknown option " + std::string(arg) + "\n"};
                }
                table.add_path(std::filesystem::path(arg));
            }

            co_yield table.hide(context.text());
            context.set_silent(true);
            context.set_no_clipboard(true);
            context.published().set(fact_keys::path_alias, alias::encode(table));
        }

        // `.paths.reveal`: the inverse transform, for the end of a chain or before a
        // prompt that needs the real paths.
        node_task execute_paths_reveal() {
            if (!context.args().empty()) {
                throw usage_error{"prompt paths.reveal: does not take arguments\n"};
            }

            auto const fact = context.prior().get(fact_keys::path_alias);
            if (!fact) {
                throw soft_error{"prompt paths.reveal: no .paths.hide earlier in the chain\n"};
            }

            auto const table = alias::decode(*fact);
            if (!table) {
                throw soft_error{"prompt paths.reveal: the path mapping is corrupt\n"};
            }

            co_yield table->reveal(context.text());
            context.set_silent(true);
            context.set_no_clipboard(true);
        }

        constexpr std::string_view help_paths_hide = R"HELP(Usage: prompt <other prompts...> .paths.hide [PATH...]

Replace the workspace's real absolute paths in the chain context with a stable,
non-existent placeholder directory (`/prompt-ws-<hash>`), and publish the mapping
so every later `.ai.*` sink hides what it sends and reveals the answer it gets
back. The placeholder is a hash of the normalized canonical path, so the same
project always gets the same one and a resumed `.ai.reply` chat stays coherent.

The working directory and the git root are mapped automatically; extra PATH
arguments are mapped too. Nothing is printed or copied: the context is rewritten
in place, so `.paths.hide` can sit anywhere before an AI sink.

Examples:
  prompt .note "fix app/prompt/main.cpp" .paths.hide .chat.dseek
  prompt .files src/a.cpp .paths.hide .chat.gap .paths.reveal
)HELP";

        constexpr std::string_view help_paths_reveal = R"HELP(Usage: prompt <other prompts...> .paths.reveal

Translate the placeholder workspace paths in the chain context back to the real
ones, using the mapping a `.paths.hide` earlier in the chain published. Nothing
is printed or copied: the context is rewritten in place.

Examples:
  prompt .note "review this" .paths.hide .chat.dseek .paths.reveal
)HELP";

    } // namespace

    // This file registers two silent sinks: `.paths.hide` and `.paths.reveal`.
    DANA_TOOL({
      .name           = "paths.hide",
      .summary        = "Replace real workspace paths in the chain context with a stable placeholder directory.",
      .render_help_fn = help_paths_hide | dana::as_prompt,
      .step_fn        = &execute_paths_hide,
      .role           = chain_role::sink,
      .stream_output  = false,
      .category       = dana::tool_category::core,
    });

    DANA_TOOL({
      .name           = "paths.reveal",
      .summary        = "Translate the placeholder workspace paths in the chain context back to real paths.",
      .render_help_fn = help_paths_reveal | dana::as_prompt,
      .step_fn        = &execute_paths_reveal,
      .role           = chain_role::sink,
      .stream_output  = false,
      .category       = dana::tool_category::core,
    });

} // namespace dana
