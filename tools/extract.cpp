#include "../runtime/extract.hpp"

#include "../extract/render.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/sink.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"
#include "core/strings.hpp"

#include <algorithm>
#include <format>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana {

    static std::string render_help_extract();

    namespace {

        struct select_flags {
            bool json = false;
            bool list = false;
            bool pick = false;
        };

        // A published binding value never carries a trailing newline (the shape the
        // former `md.extract --select --one` output had).
        using dana::text::rstrip_newlines;

        [[noreturn]] void throw_no_match(extract::selection const& sel) {
            throw soft_error{std::format("prompt extract: no matching {} blocks (try --list, --kind any, or --guess)\n",
                                         extract::selector_kind_names(sel))};
        }

    } // namespace

    static node_task execute_extract() {
        std::vector<extract::selection> entries;
        select_flags                    flags;
        bool                            options = true;
        for (auto arg : context.args()) {
            if (options && arg == "--") {
                options = false;
                continue;
            }
            if (options && arg == "--json") {
                flags.json = true;
                continue;
            }
            if (options && arg == "--list") {
                flags.list = true;
                continue;
            }
            if (options && arg == "--pick") {
                flags.pick = true;
                continue;
            }
            if (options && arg.starts_with('-')) [[unlikely]] {
                throw usage_error{std::format("prompt extract: unknown option {}\n{}", arg, render_help_extract())};
            }
            for (auto& entry : extract::parse_plan(arg)) {
                entries.push_back(std::move(entry));
            }
        }
        if (entries.empty()) {
            if (auto expected = context.prior().get(fact_keys::expect)) {
                entries = extract::parse_plan(*expected);
            }
        }
        // `--list` is the inventory path: show every candidate instead of making
        // the ambiguous `auto` choice.
        if (entries.empty()) {
            entries.push_back(extract::parse_selection(flags.list ? "any" : "auto"));
        }

        auto const primaries = std::count_if(entries.begin(), entries.end(), [](extract::selection const& entry) {
            return entry.bind.empty();
        });
        if (primaries == 0 && entries.size() > 1) [[unlikely]] {
            throw usage_error{"prompt extract: the plan needs an unnamed (primary) selector\n" + render_help_extract()};
        }

        if (context.text().empty()) [[unlikely]] {
            throw soft_error{"prompt extract: no accumulated context to extract from\n"};
        }

        // Named entries are extracted first, each requiring exactly one match, and
        // published as their fact.
        for (auto const& entry : entries) {
            if (entry.bind.empty()) {
                continue;
            }
            auto const matches = extract::run(context.text(), entry);
            if (matches.size() != 1) [[unlikely]] {
                if (matches.empty()) {
                    throw soft_error{"prompt extract: no block matches --one\n"};
                }
                throw usage_error{std::format(
                  "prompt extract: --one needs exactly one block, got {} (narrow the selection or drop --one)\n",
                  matches.size())};
            }
            context.published().set(entry.bind, rstrip_newlines(extract::render_selection(matches, entry, false, {})));
        }

        // The primary entry replaces the chain context (a named-only single entry
        // acts as the primary too, matching `.expect`).
        extract::selection const& primary =
          primaries == 1
            ? *std::ranges::find_if(entries,
                                    [](extract::selection const& entry) {
                                        return entry.bind.empty();
                                    })
            : entries.front();
        auto matches = extract::run(context.text(), primary);

        if (flags.list) {
            // Inventory only: show the candidates on stderr and leave the chain
            // context untouched (an empty sink output is a passthrough).
            if (matches.empty()) {
                throw_no_match(primary);
            }
            context.diagnostic_buffer() = extract::render_list(matches, false);
            context.set_no_clipboard(true);
            co_return;
        }

        if (matches.empty()) {
            throw_no_match(primary);
        }
        if (flags.pick) {
            matches = extract::pick(matches, false);
        }

        if (flags.json) {
            auto array = nlohmann::ordered_json::array();
            for (auto const& m : matches) {
                array.push_back(extract::block_record(m, false));
            }
            co_yield array.dump(2) + "\n";
            co_return;
        }

        co_yield extract::render_selection(matches, primary, false, {});
    }

    static std::string render_help_extract() {
        std::string out;
        out += R"EOF(Usage: prompt <prompts...> .extract [[NAME=]SELECTOR...] [--list] [--json] [--pick]

A barrier sink that takes pieces out of the accumulated chain context with
`bin/md.extract`. With no selector it uses the plan `.expect`/`.delegate`
published, then falls back to `auto` (the only table, code block or section in
the context).

The unnamed PRIMARY selector replaces the chain context. Each `NAME=SELECTOR`
entry is extracted at the same time (requiring exactly one match) and published
as the fact NAME, so a later `.save`, `.each` or prompt can read it:
`command:prompt save.stem=field:filename` gives `.save` the AI's file name.

SELECTOR is the shared md.extract grammar: table[:col1,col2], code[:lang],
section[:heading], command[:program], field:label, frontmatter, any, auto, and
@N for the Nth match. See `md.extract --kinds`.
)EOF";
        out += render_sink_help();
        out += R"EOF(
Extraction options:
  --list   List the primary candidates on stderr and keep the context (default: replace)
  --json   Emit md.extract's JSON block records for the primary instead of rendered text
  --pick   Choose the primary candidate with fzf

Examples:
  prompt .delegate .chat.dseek .extract .exec
  prompt .delegate .chat.dseek .extract .save
  prompt .note "make a prompt" .delegate .chat.dseek .extract command:prompt save.stem=field:filename .save

)EOF";
        return out;
    }

    std::string extract_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args);
        if (!operand.empty()) {
            return "Extract " + std::string(operand);
        }
        return "Extract answer";
    }

    DANA_TOOL({
      .name           = "extract",
      .summary        = "Take tables, code blocks, sections, commands or labelled values out of the chain context, "
                        "using the shape the AI was asked for.",
      .render_help_fn = &render_help_extract,
      .step_fn        = &execute_extract,
      .role           = chain_role::sink,
      .complete_fn    = &extract::complete_selector,
      .title_fn       = &extract_title,
      .category       = dana::tool_category::core,
    });

} // namespace dana
