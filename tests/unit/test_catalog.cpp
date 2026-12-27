// The dynamic catalog (Phase 4): session facts add/drop tools, a descriptor's
// availability hook hides a session-scoped tool, and the per-turn snapshot
// only rejects a tool that was advertised and then changed or disappeared.
// Catalog omission is not authorization: a direct call to a hidden tool still
// goes through the executor and policy.
#include "../../runtime/basic_context.hpp"
#include "../../runtime/catalog_context.hpp"
#include "../../runtime/catalog_snapshot.hpp"
#include "../../runtime/facts.hpp"
#include "../../runtime/stage.hpp"
#include "../../runtime/tool_call.hpp"
#include "../../runtime/tool_exec.hpp"
#include "../../runtime/tool_registry.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

using namespace dana;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    std::optional<std::filesystem::path> resolve_existing(std::string_view wanted) {
        std::filesystem::path path{std::string(wanted)};
        std::error_code       ec;
        if (std::filesystem::is_regular_file(path, ec) || std::filesystem::is_directory(path, ec)) {
            return path;
        }
        return std::nullopt;
    }

    struct fixture {
        facts        prior;
        environment  env;
        stdin_source in;

        fixture() {
            env.resolve_input_file = &resolve_existing;
        }

        [[nodiscard]] basic_context make(dana::access granted = dana::access::all) {
            return {"test", {}, prior, env, in, {}, 0, {}, nullptr, std::nullopt, granted};
        }

        [[nodiscard]] catalog_context context(dana::access granted = dana::access::all) {
            return catalog_context{
              .session_id = {},
              .workspace  = env.working_dir.string(),
              .prior      = &prior,
              .granted    = granted,
            };
        }

        template <typename Fn>
        decltype(auto) with_context(dana::access granted, Fn&& fn) {
            auto                      c = make(granted);
            dana::dynamic_scope const scope{c};
            return std::forward<Fn>(fn)();
        }

        template <typename Fn>
        decltype(auto) with_context(Fn&& fn) {
            return with_context(dana::access::all, std::forward<Fn>(fn));
        }
    };

    std::string tool_names(fixture& ctx) {
        std::vector<std::string> const args{"--for", "chat", "--format", "names"};
        text::string_views const       views(args);
        return ctx.with_context([&] {
            return std::string(run_sub_tool("tools", views, std::nullopt, nullptr, false).out());
        });
    }

    bool names_contain(std::string const& names, std::string_view wanted) {
        std::size_t start = 0;
        while (start <= names.size()) {
            std::size_t const      end = names.find('\n', start);
            std::string_view const item =
              std::string_view(names).substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (item == wanted) {
                return true;
            }
            if (end == std::string::npos) {
                break;
            }
            start = end + 1;
        }
        return false;
    }

    void test_plain_session_hides_tidy_tools() {
        fixture    ctx;
        auto const names = tool_names(ctx);
        check(!names_contain(names, "clang-tidy"), "plain: clang-tidy is hidden");
        check(!names_contain(names, "nolint"), "plain: nolint is hidden");
        check(names_contain(names, "read"), "plain: ordinary tools remain");

        auto const* tidy = find_tool("clang-tidy");
        check(tidy != nullptr && tidy->tool_available_fn != nullptr, "plain: clang-tidy has an availability hook");
        if (tidy != nullptr && tidy->tool_available_fn != nullptr) {
            check(!tidy->tool_available_fn(ctx.context()), "plain: availability hook says no");
        }
    }

    void test_tool_extra_adds_tidy_tools() {
        fixture ctx;
        ctx.prior.set(fact_keys::tool_extra, "clang-tidy\nnolint");
        auto const names = tool_names(ctx);
        check(names_contain(names, "clang-tidy"), "extra: clang-tidy advertised");
        check(names_contain(names, "nolint"), "extra: nolint advertised");

        auto const* tidy = find_tool("clang-tidy");
        check(tidy != nullptr && tidy->tool_available_fn != nullptr && tidy->tool_available_fn(ctx.context()),
              "extra: availability hook says yes");
    }

    void test_tool_exclude_drops_tool() {
        fixture ctx;
        ctx.prior.set(fact_keys::tool_exclude, "read");
        auto const names = tool_names(ctx);
        check(!names_contain(names, "read"), "exclude: read dropped");
        check(names_contain(names, "write"), "exclude: other tools remain");
    }

    void test_capability_filters_catalog() {
        fixture ctx;

        auto const read_names =
          [&](dana::access granted, std::vector<std::string> args = {"--for", "chat", "--format", "names"}) {
              text::string_views const views(args);
              return ctx.with_context(granted, [&] {
                  return std::string(run_sub_tool("tools", views, std::nullopt, nullptr, false).out());
              });
          };

        auto const read_only = read_names(dana::access::read);
        check(names_contain(read_only, "read"), "capability: read advertised with read");
        check(names_contain(read_only, "grep"), "capability: grep advertised with read");
        check(!names_contain(read_only, "todowrite"), "capability: todowrite hidden without todo");
        check(!names_contain(read_only, "edit"), "capability: edit hidden without write");
        check(!names_contain(read_only, "write"), "capability: write hidden without write");
        check(!names_contain(read_only, "cli"), "capability: cli hidden without executable");
        check(!names_contain(read_only, "run"), "capability: run hidden without executable");
        check(!names_contain(read_only, "question"), "capability: question hidden without question");
        check(!names_contain(read_only, "subagent"), "capability: subagent hidden without subagent");

        auto const inspect = read_names(dana::read_only_access());
        check(names_contain(inspect, "read"), "capability: inspect advertises read");
        check(names_contain(inspect, "cli"), "capability: inspect advertises cli");
        check(!names_contain(inspect, "run"), "capability: inspect hides run without write");
        check(!names_contain(inspect, "edit"), "capability: inspect hides edit");
        check(!names_contain(inspect, "question"), "capability: inspect hides question");
        check(!names_contain(inspect, "todowrite"), "capability: inspect hides todowrite");
        check(!names_contain(inspect, "subagent"), "capability: inspect hides subagent");

        auto const plan = read_names(dana::read_only_access(access::question | access::todo));
        check(names_contain(plan, "todowrite"), "capability: plan advertises todowrite");
        check(!names_contain(plan, "run"), "capability: plan still hides run");

        auto const exec_only = read_names(dana::access::read | access::executable);
        check(names_contain(exec_only, "cli"), "capability: cli advertised with executable");
        check(!names_contain(exec_only, "run"), "capability: run needs executable and write");
        check(!names_contain(exec_only, "edit"), "capability: executable does not grant write");

        auto const forced = read_names(dana::access::read, {"--for", "chat", "--format", "names", "--only", "edit"});
        check(!names_contain(forced, "edit"), "capability: --only cannot widen the grant");

        auto const write_only = read_names(dana::access::write);
        check(names_contain(write_only, "edit"), "capability: edit advertised with write");
        check(!names_contain(write_only, "read"), "capability: read hidden without read");
    }

    void test_snapshot_validation() {
        auto const path = std::filesystem::temp_directory_path() / "dana_catalog_snapshot.txt";
        std::ofstream(path) << "alpha\nbeta\n";

        fixture     ctx;
        auto const* read = find_tool("read");
        check(read != nullptr && read->input.has_value(), "snapshot: read is callable");

        tool_call::call call;
        call.id    = "call_0";
        call.name  = "read";
        call.input = {
          {"file", path.string()},
        };

        tool_execute_options opts;
        opts.yes = true;

        // A snapshot that names `read` with the current schema lets it run.
        catalog_snapshot fresh;
        fresh.entries.push_back({.name = "read", .fingerprint = tool_schema_fingerprint(*read)});
        opts.snapshot        = &fresh;
        auto const fresh_res = ctx.with_context([&] {
            return execute_tool(call, ctx.context(), opts);
        });
        check(ok(fresh_res), "snapshot: matching entry runs");

        // A changed schema is a stale catalog: unavailable, not executed.
        catalog_snapshot stale;
        stale.entries.push_back({.name = "read", .fingerprint = "not-the-current-schema"});
        opts.snapshot        = &stale;
        auto const stale_res = ctx.with_context([&] {
            return execute_tool(call, ctx.context(), opts);
        });
        check(stale_res.status == tool_status::unavailable, "snapshot: changed tool is unavailable");

        // A tool that was advertised and then disappeared is unavailable too.
        catalog_snapshot vanished;
        vanished.entries.push_back({.name = "no-such-tool", .fingerprint = "x"});
        opts.snapshot = &vanished;
        tool_call::call missing;
        missing.id             = "call_1";
        missing.name           = "no-such-tool";
        auto const missing_res = ctx.with_context([&] {
            return execute_tool(missing, ctx.context(), opts);
        });
        check(missing_res.status == tool_status::unavailable, "snapshot: disappeared tool is unavailable");

        // A tool never advertised is not rejected by the snapshot: it still goes
        // through the executor (and its policy allow rule).
        catalog_snapshot const empty;
        opts.snapshot       = &empty;
        auto const open_res = ctx.with_context([&] {
            return execute_tool(call, ctx.context(), opts);
        });
        check(ok(open_res), "snapshot: a hidden tool called directly still runs through policy");

        // The same holds when the catalog fact hides it: facts shape the catalog,
        // they do not authorize. No snapshot at all, as a direct `.tools.run`
        // call would do.
        fixture excluded;
        excluded.prior.set(fact_keys::tool_exclude, "read");
        tool_execute_options direct;
        direct.yes            = true;
        auto const direct_res = excluded.with_context([&] {
            return execute_tool(call, excluded.context(), direct);
        });
        check(ok(direct_res), "exclude: a directly called hidden tool still runs through policy");

        // Availability is different: a session-scoped tool that cannot run here
        // is `unavailable`, even when called directly.
        fixture         plain;
        tool_call::call tidy_call;
        tidy_call.id    = "call_2";
        tidy_call.name  = "clang-tidy";
        tidy_call.input = {
          {"FILE", path.string()},
        };
        auto const tidy_res = plain.with_context([&] {
            return execute_tool(tidy_call, plain.context(), direct);
        });
        check(tidy_res.status == tool_status::unavailable, "availability: a session-scoped tool is unavailable");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    // Reproduce the loop's real snapshot path: build the native catalog, parse
    // it into ordinary `nlohmann::json` (keys sorted), fingerprint it the way
    // `tools/ai.cpp` does, then execute through the executor. This catches a
    // serialization mismatch between the snapshot and `tool_schema_fingerprint`.
    void test_snapshot_from_native_catalog() {
        auto const path = std::filesystem::temp_directory_path() / "dana_catalog_native.txt";
        std::ofstream(path) << "alpha\nbeta\n";

        fixture                        ctx;
        std::vector<std::string> const args{"--for", "native"};
        text::string_views const       views(args);
        auto const                     catalog = ctx.with_context([&] {
            return run_sub_tool("tools", views, std::nullopt, nullptr, false);
        });
        auto const                     parsed  = nlohmann::json::parse(catalog.out(), nullptr, false);
        check(!parsed.is_discarded() && parsed.is_array(), "native catalog: parses");

        catalog_snapshot snapshot;
        for (auto const& tool : parsed) {
            auto const& fn = tool.at("function");
            snapshot.entries.push_back({
              .name        = fn.at("name").get<std::string>(),
              .fingerprint = fn.at("parameters").dump(),
            });
        }
        check(snapshot.contains("read"), "native catalog: read advertised");

        tool_call::call call;
        call.id    = "call_0";
        call.name  = "read";
        call.input = {
          {"file", path.string()},
        };

        tool_execute_options opts;
        opts.yes       = true;
        opts.snapshot  = &snapshot;
        auto const res = ctx.with_context([&] {
            return execute_tool(call, ctx.context(), opts);
        });
        check(ok(res), "native catalog: snapshot fingerprint matches execution");

        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

} // namespace

int main() {
    test_plain_session_hides_tidy_tools();
    test_tool_extra_adds_tidy_tools();
    test_tool_exclude_drops_tool();
    test_capability_filters_catalog();
    test_snapshot_validation();
    test_snapshot_from_native_catalog();

    if (failures != 0) {
        std::println(stderr, "{} catalog checks failed", failures);
        return 1;
    }
    return 0;
}
