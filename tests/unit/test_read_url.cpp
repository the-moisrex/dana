#include "../../prompts/read_url.hpp"

#include <cstdio>
#include <string_view>

int main() {
    using dana::read_url::raw;
    bool failed = false;
    auto check  = [&](std::string_view input, std::string_view expected) {
        if (raw(input) != expected) {
            std::fprintf(stderr, "FAIL: raw URL conversion for %.*s\n", static_cast<int>(input.size()), input.data());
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
