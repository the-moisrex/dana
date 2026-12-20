// `.each` runs its body in-process from the structured body sub-plan (no child
// prompt processes or PROMPT_INNER* environment).

#include "../../runtime/basic_context.hpp"
#include "../../runtime/invoke.hpp"
#include "../../runtime/tool_registry.hpp"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    void check_contains(std::string_view actual, std::string_view needle, std::string_view what) {
        if (!actual.contains(needle)) {
            std::cerr << "FAIL: " << what << "\n  missing: " << needle << "\n  actual:  " << actual << '\n';
            ++failures;
        }
    }

    struct fixture {
        std::string        text;
        std::vector<std::string_view> args;
        std::vector<std::string_view> body;
        std::vector<dana::prompt_invocation> body_plan;
        dana::facts        prior;
        dana::environment  env;
        dana::stdin_source input;
        dana::chain_state  chain;

        dana::view make_view(std::size_t index = 0) {
            return dana::view{
              .name   = "each",
              .args   = dana::text::string_views(args),
              .text   = text,
              .index  = index,
              .body   = dana::text::string_views(body),
              .prior_ = &prior,
              .env_   = &env,
              .in_    = &input,
              .chain  = &chain,
            };
        }
    };

    dana::result run_each(fixture& f) {
        auto const* desc = dana::find_tool("each");
        check(desc != nullptr, "each descriptor registered");
        dana::chain_cursor cursor;
        std::vector<dana::tool_descriptor const*> descs;
        for (auto const& inv : f.body_plan) {
            descs.push_back(dana::find_tool(inv.name));
        }
        cursor.plan       = descs;
        cursor.end        = descs.size();
        cursor.body_plan  = f.body_plan;
        cursor.body_descs = descs;
        cursor.body_end   = f.body_plan.size();
        dana::basic_context ctx(f.make_view(), dana::invocation_options{.chain = &f.chain, .cursor = &cursor});
        dana::invoke_tool(*desc, ctx);
        return ctx.release_result();
    }

    fixture make_table_fixture() {
        fixture f;
        f.text = "| name |\n|---|\n| alpha |\n| beta |\n";
        f.args = {"table:name"};
        f.body = {"note", "{item}"};
        dana::prompt_invocation note;
        note.name = "note";
        note.args = {"{item}"};
        f.body_plan.push_back(note);
        return f;
    }

} // namespace

int main() {
    {
        auto f = make_table_fixture();
        auto out = run_each(f);
        check_contains(out.out, "## alpha", "each emits item header");
        check_contains(out.out, "alpha", "each runs body for first item");
        check_contains(out.out, "beta", "each runs body for second item");
    }
    {
        auto f = make_table_fixture();
        f.args = {"table:name", "--list", "--no-header"};
        f.body.clear();
        f.body_plan.clear();
        auto out = run_each(f);
        check_contains(out.stderr_buffer, "2 items:", "each --list lists items on stderr");
        check_contains(out.stderr_buffer, "alpha", "each --list includes first label");
    }
    {
        auto f = make_table_fixture();
        f.args = {"table:name", "--print"};
        auto out = run_each(f);
        check_contains(out.out, "prompt note alpha", "each --print prints substituted command");
        check_contains(out.out, "prompt note beta", "each --print prints every item");
    }
    {
        auto f = make_table_fixture();
        f.args = {"table:name", "--json"};
        auto out = run_each(f);
        check_contains(out.out, "\"index\": 1", "each --json includes first item");
        check_contains(out.out, "\"stdout\": \"\\nalpha\\n\\n\"", "each --json captures body stdout");
    }

    if (failures != 0) {
        std::cerr << failures << " each in-process check(s) failed\n";
        return 1;
    }
    std::cout << "each in-process tests passed\n";
    return 0;
}
