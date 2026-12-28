#include "../runtime/basic_context.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/extract.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <algorithm>
#include <format>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    constexpr std::string_view help_expect =
      R"HELP(Usage: prompt <prompts...> .expect [NAME=]SELECTOR [[NAME=]SELECTOR...] <ai sink>

State the shape of the answer the AI should return, and remember it for the
extraction stage. The instruction is appended to the chain context (so the next
sink sees it) and the plan is published as a fact, so `.extract`, `.each` and
`.exec` need no selector of their own. The sink replaces the context with the
answer, so the contract itself never leaks into later prompts.

Exactly one selector is the unnamed PRIMARY: its result replaces the chain
context. Any `NAME=SELECTOR` entries are extra values, extracted at the same
time and published as the fact NAME (`save.stem=field:filename` gives `.save`
its file name). `.each` and `.exec` use the primary entry only.

SELECTOR is the shared `md.extract` grammar:

  table[:col1,col2]   one Markdown table (optionally projected columns)
  code[:lang]         one fenced code block, optionally in that language
  section[:heading]   one Markdown section
  command[:program]   one fenced shell block with a `program` command line
  field:label         the value of a `label: value` line
  frontmatter         a leading YAML/TOML frontmatter block
  none                plain prose, no fences/tables/headings
  auto                let the extractor choose the only table/code/section
  @N                  the Nth match (e.g. table:symbol@2)

Examples:
  prompt .note "screen TSE banks" .expect table:symbol,reason .chat.dseek .extract
  prompt .note "fix it" .delegate .chat.dseek .extract .exec
  prompt .note "make a prompt" .delegate .chat.dseek \
    .expect command:prompt save.stem=field:filename .extract .save

Options:
  -h, --help   Show this help.
)HELP";

    static node_task execute_expect() {
        std::vector<extract::selection> entries;
        for (auto arg : context.args()) {
            if (arg.starts_with('-')) {
                throw usage_error{std::format("prompt expect: unknown option {}\n{}", arg, std::string(help_expect))};
            }
            auto parsed = extract::parse_plan(arg);
            if (parsed.empty()) {
                throw usage_error{std::format("prompt expect: empty selector {}\n{}", arg, std::string(help_expect))};
            }
            for (auto& entry : parsed) {
                entries.push_back(std::move(entry));
            }
        }
        if (entries.empty()) {
            throw usage_error{"prompt expect: a selector is required (e.g. table:symbol, command:prompt, none)\n" +
                              std::string(help_expect)};
        }
        // The primary (unnamed) entry is the shape that replaces the context; the
        // named entries are extra values `.extract` publishes as facts.
        auto const primaries = std::count_if(entries.begin(), entries.end(), [](extract::selection const& entry) {
            return entry.bind.empty();
        });
        if (primaries != 1) {
            throw usage_error{
              "prompt expect: the plan needs exactly one unnamed (primary) selector\n" + std::string(help_expect)};
        }
        std::stable_sort(entries.begin(), entries.end(), [](extract::selection const& a, extract::selection const& b) {
            return a.bind.empty() && !b.bind.empty();
        });

        co_yield entries.size() == 1 ? extract::contract_for(entries.front()) : extract::combined_contract(entries);
        context.published().set(fact_keys::expect, extract::format_plan(entries));
    }

    std::string expect_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args);
        if (!operand.empty()) {
            return "Expect " + std::string(operand);
        }
        return "Expect answer shape";
    }

    DANA_TOOL({
      .name           = "expect",
      .summary        = "State the exact response shape the AI should return and publish it for the following "
                        "extraction stage.",
      .render_help_fn = help_expect | dana::as_help,
      .step_fn        = &execute_expect,
      .complete_fn    = &extract::complete_selector,
      .title_fn       = &expect_title,
      .category       = dana::tool_category::core,
    });

} // namespace dana
