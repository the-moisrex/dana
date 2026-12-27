// Dynamic scoping for the ambient invocation context: bind/restore, nested
// overrides, unbound and bound-move assertions, and parent-context restoration
// across an in-process sub-tool invocation.

#include "../../runtime/basic_context.hpp"
#include "../../runtime/dynamic_scope.hpp"
#include "../../runtime/invoke.hpp"
#include "../../runtime/stage.hpp"
#include "../../runtime/tool_descriptor.hpp"

#include <csignal>
#include <fcntl.h>
#include <functional>
#include <iostream>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

    using dana::context;

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    void check_equal(std::string_view actual, std::string_view expected, std::string_view what) {
        if (actual != expected) {
            std::cerr << "FAIL: " << what << "\n  expected: " << expected << "\n  actual:   " << actual << '\n';
            ++failures;
        }
    }

    bool dies_with_abort(std::function<void()> const& action) {
        pid_t const pid = ::fork();
        if (pid == 0) {
            int const devnull = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
            if (devnull >= 0) {
                ::dup2(devnull, STDERR_FILENO);
                ::close(devnull);
            }
            action();
            ::_exit(0);
        }
        if (pid < 0) {
            return false;
        }
        int status = 0;
        if (::waitpid(pid, &status, 0) < 0) {
            return false;
        }
        return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
    }

    struct fixture {
        dana::facts        prior;
        dana::environment  env;
        dana::stdin_source in;

        dana::basic_context make(std::string_view name = "probe", std::vector<std::string_view> const& args = {}) {
            return {name, dana::text::string_views(args), prior, env, in};
        }
    };

    dana::node_task nested_node() {
        std::vector<std::string_view> const args = {"hello"};
        auto const child = dana::run_sub_tool("note", dana::text::string_views(args), std::nullopt);
        context.emit(std::string{"child="} + std::string{child.out()});
        context.emit("|parent=");
        context.emit(context.name());
        co_return;
    }

    void test_bind_nested_and_restore() {
        fixture f;
        auto    first  = f.make("first");
        auto    second = f.make("second");

        check(dana::basic_context::instance() == nullptr, "no context is bound initially");
        {
            dana::dynamic_scope const outer{first};
            check(dana::basic_context::instance() == &first, "scope binds the first context");
            context.emit("a");
            {
                dana::dynamic_scope const inner{second};
                check(dana::basic_context::instance() == &second, "nested scope overrides the binding");
                context.emit("b");
            }
            check(dana::basic_context::instance() == &first, "nested scope restores the outer binding");
            context.emit("a2");
        }
        check(dana::basic_context::instance() == nullptr, "scope destruction restores the previous binding");
        check_equal(first.out(), "aa2", "first context captured only its own emissions");
        check_equal(second.out(), "b", "second context captured only its own emission");
    }

    void test_thread_binding_exchange() {
        using binding        = dana::basic_context::binding;
        auto* const previous = binding::exchange(nullptr);
        check(binding::instance() == nullptr, "exchange sets the active pointer");
        auto* const sentinel = reinterpret_cast<dana::basic_context*>(std::uintptr_t{1});
        check(binding::exchange(sentinel) == nullptr, "exchange returns the previous pointer");
        check(binding::instance() == sentinel, "exchange leaves the new pointer active");
        (void) binding::exchange(previous);
    }

    void test_unbound_access_asserts() {
        check(dies_with_abort([] {
                  (void) context.name();
              }),
              "accessing the ambient context without a binding asserts");
    }

    void test_bound_move_asserts() {
        check(dies_with_abort([] {
                  fixture                   f;
                  auto                      bound = f.make("bound");
                  dana::dynamic_scope const scope{bound};
                  dana::basic_context const moved(std::move(bound));
                  (void) moved;
              }),
              "moving a bound context asserts");

        check(dies_with_abort([] {
                  fixture                   f;
                  auto                      bound = f.make("bound");
                  auto                      other = f.make("other");
                  dana::dynamic_scope const scope{bound};
                  bound = std::move(other);
              }),
              "overwriting a bound context asserts");
    }

    void test_nested_invocation_restores_parent() {
        fixture                             f;
        std::vector<std::string_view> const args;
        auto                                parent = f.make("parent", args);
        dana::tool_descriptor const         desc{.name = "nested", .step_fn = &nested_node};
        dana::invoke_tool(desc, parent);
        check_equal(parent.out(), "child=\nhello\n\n|parent=parent", "sub-tool output returns to the parent node");
        check(dana::basic_context::instance() == nullptr, "invocation leaves no context bound");
    }

} // namespace

int main() {
    test_bind_nested_and_restore();
    test_thread_binding_exchange();
    test_unbound_access_asserts();
    test_bound_move_asserts();
    test_nested_invocation_restores_parent();

    if (failures != 0) {
        std::cerr << failures << " dynamic scope test(s) failed\n";
        return 1;
    }
    std::cout << "dynamic scope tests passed\n";
    return 0;
}
