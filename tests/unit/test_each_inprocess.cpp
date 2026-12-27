// `.each` runs its body in-process from the structured body sub-plan (no child
// prompt processes or process-wide environment state).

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
        std::string                          text;
        std::vector<std::string_view>        args;
        std::vector<std::string_view>        body;
        std::vector<dana::prompt_invocation> body_plan;
        dana::facts                          prior;
        dana::environment                    env;
        dana::stdin_source                   input;
        dana::chain_state                    chain;
    };

    struct outcome {
        std::string out;
        std::string err;
    };

    outcome run_each(fixture& f) {
        auto const* desc = dana::find_tool("each");
        check(desc != nullptr, "each descriptor registered");
        dana::chain_cursor                        cursor;
        std::vector<dana::tool_descriptor const*> descs;
        descs.reserve(f.body_plan.size());
        for (auto const& inv : f.body_plan) {
            descs.push_back(dana::find_tool(inv.name));
        }
        cursor.plan       = descs;
        cursor.end        = descs.size();
        cursor.body_plan  = f.body_plan;
        cursor.body_descs = descs;
        cursor.body_end   = f.body_plan.size();
        dana::basic_context ctx(
          "each",
          dana::text::string_views(f.args),
          f.prior,
          f.env,
          f.input,
          f.text,
          0,
          dana::text::string_views(f.body),
          &f.chain,
          std::nullopt,
          dana::access::all,
          false,
          dana::invocation_options{.chain = &f.chain, .cursor = &cursor, .cancel = {}});
        dana::invoke_tool(*desc, ctx);
        return {.out = std::string(ctx.out()), .err = std::string(ctx.err())};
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
        auto       f   = make_table_fixture();
        auto const out = run_each(f);
        check_contains(out.out, "## alpha", "each emits item header");
        check_contains(out.out, "alpha", "each runs body for first item");
        check_contains(out.out, "beta", "each runs body for second item");
    }
    {
        auto f = make_table_fixture();
        f.args = {"table:name", "--list", "--no-header"};
        f.body.clear();
        f.body_plan.clear();
        auto const out = run_each(f);
        check_contains(out.err, "2 items:", "each --list lists items on stderr");
        check_contains(out.err, "alpha", "each --list includes first label");
    }
    {
        auto f         = make_table_fixture();
        f.args         = {"table:name", "--print"};
        auto const out = run_each(f);
        check_contains(out.out, "prompt note alpha", "each --print prints substituted command");
        check_contains(out.out, "prompt note beta", "each --print prints every item");
    }
    {
        auto f         = make_table_fixture();
        f.args         = {"table:name", "--json"};
        auto const out = run_each(f);
        check_contains(out.out, "\"index\": 1", "each --json includes first item");
        check_contains(out.out, R"("stdout": "\nalpha\n\n")", "each --json captures body stdout");
    }

    if (failures != 0) {
        std::cerr << failures << " each in-process check(s) failed\n";
        return 1;
    }
    std::cout << "each in-process tests passed\n";
    return 0;
}
