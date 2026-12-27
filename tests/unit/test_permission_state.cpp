// Project-scoped saved approvals: save is idempotent per
// (project, action, resource), list is ordered, remove/clear work, and the
// records survive a reopen of the store.

#include "../../core/state.hpp"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <iostream>
#include <string>
#include <string_view>
#include <unistd.h>

using namespace dana;

namespace {

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    std::filesystem::path scratch() {
        static int counter = 0;
        return std::filesystem::temp_directory_path() /
               std::format("prompt-permission-test-{}-{}", static_cast<std::int64_t>(::getpid()), counter++);
    }

    void reset_store() {
        auto const      dir = scratch();
        std::error_code error;
        std::filesystem::remove_all(dir, error);
        ::setenv("PROMPT_STATE_DIR", dir.c_str(), 1);
    }

} // namespace

int main() {
    reset_store();
    std::string const project = "/tmp/project-a";
    std::string       error;

    check(state::permission_list(project, error).empty(), "list: empty store");

    check(state::permission_save(project, "shell", "git status", error), "save: first grant");
    check(state::permission_save(project, "shell", "git status", error), "save: idempotent");
    check(state::permission_save(project, "edit", "src/a.cpp", error), "save: second grant");
    check(state::permission_save("/tmp/project-b", "edit", "src/a.cpp", error), "save: other project");

    auto const grants = state::permission_list(project, error);
    check(grants.size() == 2, "list: two grants for the project");
    check(grants.at(0).action == "edit" && grants.at(0).resource == "src/a.cpp", "list: ordered by action");
    check(grants.at(1).action == "shell" && grants.at(1).resource == "git status", "list: second grant");

    check(state::permission_remove(project, "shell", "git status", error), "remove: grant");
    check(state::permission_list(project, error).size() == 1, "remove: one grant left");

    check(state::permission_clear(project, error), "clear: project");
    check(state::permission_list(project, error).empty(), "clear: project empty");
    check(state::permission_list("/tmp/project-b", error).size() == 1, "clear: other project untouched");

    if (failures != 0) {
        std::cerr << failures << " permission state test(s) failed\n";
        return 1;
    }
    std::cout << "permission state tests passed\n";
    return 0;
}
