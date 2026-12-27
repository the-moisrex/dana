#include "../../tools/read_url.hpp"

#include <cstdio>
#include <print>
#include <string_view>

int main() {
    using dana::read_url::raw;
    bool       failed = false;
    auto const check  = [&](std::string_view input, std::string_view expected) {
        if (raw(input) != expected) {
            std::println(stderr, "FAIL: raw URL conversion for {:.{}}", input.data(), static_cast<int>(input.size()));
            failed = true;
        }
    };
    check("https://github.com/anomalyco/opencode/blob/dev/packages/schema/src/permission.ts",
          "https://raw.githubusercontent.com/anomalyco/opencode/dev/packages/schema/src/permission.ts");
    check("https://gitlab.com/group/project/-/blob/main/src/file.cpp",
          "https://gitlab.com/group/project/-/raw/main/src/file.cpp");
    check("https://bitbucket.org/team/project/src/main/src/file.cpp",
          "https://bitbucket.org/team/project/raw/main/src/file.cpp");
    check("https://example.com/file.txt", "https://example.com/file.txt");
    return failed ? 1 : 0;
}
