// Created by moisrex on 12/7/26.

#include "./langs.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <string_view>

namespace dana {

    [[nodiscard]] std::string_view guess_lang(std::string_view const text) noexcept {
        // 1. Trim leading whitespace
        auto const start = text.find_first_not_of(" \t\r\n");
        if (start == std::string_view::npos) {
            return {};
        }
        std::string_view const src = text.substr(start);

        // 2. Shebang check (strictly inspect ONLY the first line)
        if (src.starts_with("#!")) {
            auto const             first_line_end = src.find_first_of("\r\n");
            std::string_view const shebang        = src.substr(0, first_line_end);

            if (shebang.contains("python")) {
                return "python";
            }
            if (shebang.contains("node") || shebang.contains("deno") || shebang.contains("bun")) {
                return "javascript";
            }
            if (shebang.contains("bash")) {
                return "bash";
            }
            if (shebang.contains("zsh")) {
                return "zsh";
            }
            if (shebang.contains("sh")) {
                return "sh";
            }
            if (shebang.contains("perl")) {
                return "perl";
            }
            if (shebang.contains("ruby")) {
                return "ruby";
            }
            if (shebang.contains("php")) {
                return "php";
            }
            return "bash";
        }

        // 3. Quick structural / markup checks (High confidence prefixes)
        if (src.starts_with("<?php")) {
            return "php";
        }
        if (src.starts_with("<?xml") || src.starts_with("<!DOCTYPE html") || src.starts_with("<html")) {
            return "html";
        }
        if (src.starts_with("---") && (src.contains("\n---") || src.contains(": "))) {
            return "yaml";
        }
        if (((src.starts_with('{') && src.ends_with('}')) || (src.starts_with('[') && src.ends_with(']'))) &&
            (src.contains("\": ") || src.contains("\":\"")))
        {
            return "json";
        }

        // 4. Sample a budget prefix for deep content inspection
        // Scanning the first 4KB-8KB is more than enough to detect language signatures
        // without scanning massive megabyte-sized files.
        constexpr std::size_t  kMaxScanLength = 4096;
        std::string_view const sample         = src.substr(0, std::min(src.size(), kMaxScanLength));

        // 5. High-confidence distinctive markers
        // C++
        static constexpr std::array<std::string_view, 10> kCppExact = {
          "#include <",
          "#include \"",
          "#pragma once",
          "std::",
          "template<",
          "template <",
          "constexpr ",
          "nullptr",
          "cout <<",
          "cin >>",
        };
        for (auto const marker : kCppExact) {
            if (sample.contains(marker)) {
                return "cpp";
            }
        }

        // Go
        if (sample.contains("package ") && (sample.contains("func ") || sample.contains("import ("))) {
            return "go";
        }

        // Rust
        if ((sample.contains("fn ") || sample.contains("pub fn ")) &&
            (sample.contains("let mut ") || sample.contains("impl ") || sample.contains("use std::")))
        {
            return "rust";
        }

        // Java / C#
        if (sample.contains("public class ") || sample.contains("public static void main")) {
            if (sample.contains("System.out.println") || sample.contains("package ")) {
                return "java";
            }
            if (sample.contains("Console.WriteLine") || sample.contains("namespace ")) {
                return "csharp";
            }
            return "java";
        }

        // Python (Check for distinct syntax keywords)
        if ((sample.contains("def ") && sample.contains(":\n")) ||
            (sample.contains("import ") && sample.contains("from ")) || sample.contains("if __name__ == '__main__':") ||
            sample.contains("if __name__ == \"__main__\":"))
        {
            return "python";
        }

        // JavaScript / TypeScript
        if ((sample.contains("const ") || sample.contains("let ") || sample.contains("var ")) &&
            (sample.contains("console.log") || sample.contains("function(") || sample.contains("function ") ||
             sample.contains("=>") || sample.contains("export default") || sample.contains("require(")))
        {
            if (sample.contains(": string") || sample.contains(": number") || sample.contains("interface ")) {
                return "typescript";
            }
            return "javascript";
        }

        // SQL
        if ((sample.contains("SELECT ") || sample.contains("select ")) &&
            (sample.contains(" FROM ") || sample.contains(" from ") || sample.contains(" WHERE ") ||
             sample.contains(" where ")))
        {
            return "sql";
        }

        // Fallback: Check if generic C/C++ remains
        if (sample.contains("#include") || sample.contains("int main(")) {
            return "c";
        }

        return {};
    }

} // namespace dana
