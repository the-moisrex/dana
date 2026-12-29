#include "language.hpp"

#include "registry.hpp"
#include "syntax_queries.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <span>
#include <string>
#include <string_view>

extern "C" {
TSLanguage const* tree_sitter_c();
TSLanguage const* tree_sitter_cpp();
TSLanguage const* tree_sitter_python();
TSLanguage const* tree_sitter_javascript();
TSLanguage const* tree_sitter_json();
TSLanguage const* tree_sitter_bash();
TSLanguage const* tree_sitter_rust();
TSLanguage const* tree_sitter_go();
TSLanguage const* tree_sitter_diff();
TSLanguage const* tree_sitter_yaml();
}

namespace dana::syntax {

    namespace {

        using namespace std::string_view_literals;

        constexpr std::array<std::string_view, 1> kAliasesC      = {"c"sv};
        constexpr std::array<std::string_view, 5> kAliasesCpp    = {"cpp"sv, "c++"sv, "cxx"sv, "cc"sv, "hpp"sv};
        constexpr std::array<std::string_view, 4> kAliasesPython = {"python"sv, "py"sv, "python3"sv, "py3"sv};
        constexpr std::array<std::string_view, 5> kAliasesJs     = {"javascript"sv, "js"sv, "jsx"sv, "mjs"sv, "cjs"sv};
        constexpr std::array<std::string_view, 2> kAliasesJson   = {"json"sv, "jsonc"sv};
        constexpr std::array<std::string_view, 6> kAliasesBash =
          {"bash"sv, "sh"sv, "shell"sv, "zsh"sv, "console"sv, "shellsession"sv};
        constexpr std::array<std::string_view, 2> kAliasesRust = {"rust"sv, "rs"sv};
        constexpr std::array<std::string_view, 2> kAliasesGo   = {"go"sv, "golang"sv};
        constexpr std::array<std::string_view, 2> kAliasesDiff = {"diff"sv, "patch"sv};
        constexpr std::array<std::string_view, 2> kAliasesYaml = {"yaml"sv, "yml"sv};

        constexpr std::array<std::string_view, 2>  kExtC = {"c"sv, "h"sv};
        constexpr std::array<std::string_view, 10> kExtCpp =
          {"cpp"sv, "cc"sv, "cxx"sv, "c++"sv, "hpp"sv, "hh"sv, "hxx"sv, "h++"sv, "ipp"sv, "inl"sv};
        constexpr std::array<std::string_view, 3> kExtPython = {"py"sv, "pyi"sv, "pyw"sv};
        constexpr std::array<std::string_view, 4> kExtJs     = {"js"sv, "jsx"sv, "mjs"sv, "cjs"sv};
        constexpr std::array<std::string_view, 2> kExtJson   = {"json"sv, "jsonc"sv};
        constexpr std::array<std::string_view, 4> kExtBash   = {"sh"sv, "bash"sv, "zsh"sv, "ksh"sv};
        constexpr std::array<std::string_view, 1> kExtRust   = {"rs"sv};
        constexpr std::array<std::string_view, 1> kExtGo     = {"go"sv};
        constexpr std::array<std::string_view, 2> kExtDiff   = {"diff"sv, "patch"sv};
        constexpr std::array<std::string_view, 2> kExtYaml   = {"yaml"sv, "yml"sv};

        struct language_def {
            language_id                       id;
            std::string_view                  name;
            std::span<std::string_view const> aliases;
            std::span<std::string_view const> extensions;
            TSLanguage const* (*grammar)();
            char const* query;
        };

        template <std::size_t N>
        constexpr std::span<std::string_view const> span_of(std::array<std::string_view, N> const& values) noexcept {
            return {values.data(), values.size()};
        }

        constexpr std::array<language_def, 10> kLanguages = {
          language_def{
                       .id         = language_id::c,
                       .name       = "c",
                       .aliases    = span_of(kAliasesC),
                       .extensions = span_of(kExtC),
                       .grammar    = tree_sitter_c,
                       .query      = query_c,
                       },
          language_def{
                       .id         = language_id::cpp,
                       .name       = "cpp",
                       .aliases    = span_of(kAliasesCpp),
                       .extensions = span_of(kExtCpp),
                       .grammar    = tree_sitter_cpp,
                       .query      = query_cpp,
                       },
          language_def{
                       .id         = language_id::python,
                       .name       = "python",
                       .aliases    = span_of(kAliasesPython),
                       .extensions = span_of(kExtPython),
                       .grammar    = tree_sitter_python,
                       .query      = query_python,
                       },
          language_def{
                       .id         = language_id::javascript,
                       .name       = "javascript",
                       .aliases    = span_of(kAliasesJs),
                       .extensions = span_of(kExtJs),
                       .grammar    = tree_sitter_javascript,
                       .query      = query_javascript,
                       },
          language_def{
                       .id         = language_id::json,
                       .name       = "json",
                       .aliases    = span_of(kAliasesJson),
                       .extensions = span_of(kExtJson),
                       .grammar    = tree_sitter_json,
                       .query      = query_json,
                       },
          language_def{
                       .id         = language_id::bash,
                       .name       = "bash",
                       .aliases    = span_of(kAliasesBash),
                       .extensions = span_of(kExtBash),
                       .grammar    = tree_sitter_bash,
                       .query      = query_bash,
                       },
          language_def{
                       .id         = language_id::rust,
                       .name       = "rust",
                       .aliases    = span_of(kAliasesRust),
                       .extensions = span_of(kExtRust),
                       .grammar    = tree_sitter_rust,
                       .query      = query_rust,
                       },
          language_def{
                       .id         = language_id::go,
                       .name       = "go",
                       .aliases    = span_of(kAliasesGo),
                       .extensions = span_of(kExtGo),
                       .grammar    = tree_sitter_go,
                       .query      = query_go,
                       },
          language_def{
                       .id         = language_id::diff,
                       .name       = "diff",
                       .aliases    = span_of(kAliasesDiff),
                       .extensions = span_of(kExtDiff),
                       .grammar    = tree_sitter_diff,
                       .query      = query_diff,
                       },
          language_def{
                       .id         = language_id::yaml,
                       .name       = "yaml",
                       .aliases    = span_of(kAliasesYaml),
                       .extensions = span_of(kExtYaml),
                       .grammar    = tree_sitter_yaml,
                       .query      = query_yaml,
                       },
        };

        std::string lower_trim(std::string_view value) {
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())) != 0) {
                value.remove_prefix(1);
            }
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())) != 0) {
                value.remove_suffix(1);
            }
            std::string out;
            out.reserve(value.size());
            for (char const character : value) {
                out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
            }
            return out;
        }

        std::string_view first_token(std::string_view value) noexcept {
            std::size_t index = 0;
            while (index < value.size() && std::isspace(static_cast<unsigned char>(value.at(index))) == 0) {
                ++index;
            }
            return value.substr(0, index);
        }

        std::string normalize_alias(std::string_view raw) {
            auto value = lower_trim(raw);
            if (value.size() >= 2 && value.front() == '{' && value.back() == '}') {
                value = value.substr(1, value.size() - 2);
            }
            if (!value.empty() && value.front() == '.') {
                value.erase(0, 1);
            }
            constexpr std::string_view kLanguagePrefix = "language-";
            if (value.starts_with(kLanguagePrefix)) {
                value.erase(0, kLanguagePrefix.size());
            }
            return value;
        }

        constexpr std::array<detail::language_entry, 10> kEntries = {
          detail::language_entry{
                                 .id      = language_id::c,
                                 .name    = "c",
                                 .grammar = tree_sitter_c,
                                 .query   = query_c,
                                 .tags    = tags_c,
                                 },
          detail::language_entry{
                                 .id      = language_id::cpp,
                                 .name    = "cpp",
                                 .grammar = tree_sitter_cpp,
                                 .query   = query_cpp,
                                 .tags    = tags_cpp,
                                 },
          detail::language_entry{
                                 .id      = language_id::python,
                                 .name    = "python",
                                 .grammar = tree_sitter_python,
                                 .query   = query_python,
                                 .tags    = tags_python,
                                 },
          detail::language_entry{
                                 .id      = language_id::javascript,
                                 .name    = "javascript",
                                 .grammar = tree_sitter_javascript,
                                 .query   = query_javascript,
                                 .tags    = tags_javascript,
                                 },
          detail::language_entry{
                                 .id      = language_id::json,
                                 .name    = "json",
                                 .grammar = tree_sitter_json,
                                 .query   = query_json,
                                 .tags    = tags_json,
                                 },
          detail::language_entry{
                                 .id      = language_id::bash,
                                 .name    = "bash",
                                 .grammar = tree_sitter_bash,
                                 .query   = query_bash,
                                 .tags    = tags_bash,
                                 },
          detail::language_entry{
                                 .id      = language_id::rust,
                                 .name    = "rust",
                                 .grammar = tree_sitter_rust,
                                 .query   = query_rust,
                                 .tags    = tags_rust,
                                 },
          detail::language_entry{
                                 .id      = language_id::go,
                                 .name    = "go",
                                 .grammar = tree_sitter_go,
                                 .query   = query_go,
                                 .tags    = tags_go,
                                 },
          detail::language_entry{
                                 .id      = language_id::diff,
                                 .name    = "diff",
                                 .grammar = tree_sitter_diff,
                                 .query   = query_diff,
                                 .tags    = tags_diff,
                                 },
          detail::language_entry{
                                 .id      = language_id::yaml,
                                 .name    = "yaml",
                                 .grammar = tree_sitter_yaml,
                                 .query   = query_yaml,
                                 .tags    = tags_yaml,
                                 },
        };

        language_def const* resolve_def(std::string_view name) noexcept {
            auto const value = normalize_alias(name);
            if (value.empty()) {
                return nullptr;
            }
            for (auto const& def : kLanguages) {
                if (def.name == value) {
                    return &def;
                }
                for (auto const alias : def.aliases) {
                    if (alias == value) {
                        return &def;
                    }
                }
            }
            return nullptr;
        }

    } // namespace

    language_id language_id_for_name(std::string_view name) {
        auto const token = first_token(lower_trim(name));
        if (auto const* def = resolve_def(token); def != nullptr) {
            return def->id;
        }
        return language_id::none;
    }

    std::string_view language_name(language_id language) noexcept {
        if (language == language_id::none || language == language_id::count) {
            return {};
        }
        auto const index = static_cast<std::size_t>(language) - 1;
        if (index >= kLanguages.size()) {
            return {};
        }
        return kLanguages.at(index).name;
    }

    std::string canonical_language(std::string_view name) {
        auto const language = language_id_for_name(name);
        if (language == language_id::none) {
            return {};
        }
        return std::string(language_name(language));
    }

    bool is_supported_language(std::string_view name) {
        return language_id_for_name(name) != language_id::none;
    }

    std::string language_for_fence(std::string_view info) {
        return canonical_language(info);
    }

    language_id language_id_for_path(std::string_view path) noexcept {
        auto const slash      = path.find_last_of("/\\");
        auto const base       = slash == std::string_view::npos ? path : path.substr(slash + 1);
        // Keep this allocation-free: the extension table is ASCII and paths are
        // compared case-insensitively character by character.
        auto const lower_char = [](char character) noexcept {
            return (character >= 'A' && character <= 'Z') ? static_cast<char>(character - 'A' + 'a') : character;
        };
        auto const equals_ci = [&](std::string_view value, std::string_view expected) noexcept {
            if (value.size() != expected.size()) {
                return false;
            }
            for (std::size_t i = 0; i < value.size(); ++i) {
                if (lower_char(value.at(i)) != expected.at(i)) {
                    return false;
                }
            }
            return true;
        };
        if (equals_ci(base, ".bashrc") || equals_ci(base, ".bash_profile") || equals_ci(base, ".zshrc")) {
            return language_id::bash;
        }
        auto const dot = base.find_last_of('.');
        if (dot == std::string_view::npos || dot + 1 >= base.size()) {
            return language_id::none;
        }
        auto const extension = base.substr(dot + 1);
        for (auto const& def : kLanguages) {
            for (auto const candidate : def.extensions) {
                if (equals_ci(extension, candidate)) {
                    return def.id;
                }
            }
        }
        return language_id::none;
    }

    std::string language_for_path(std::string_view path) {
        auto const language = language_id_for_path(path);
        if (language == language_id::none) {
            return {};
        }
        return std::string(language_name(language));
    }

    std::string_view language_for_content(std::string_view text) {
        auto const start   = text.find_first_not_of(" \t\r\n");
        auto const trimmed = start == std::string_view::npos ? std::string_view{} : text.substr(start);
        if (trimmed.starts_with("#!")) {
            auto const line_end = trimmed.find('\n');
            auto const shebang  = lower_trim(trimmed.substr(0, line_end));
            if (shebang.contains("python")) {
                return "python";
            }
            if (shebang.contains("node")) {
                return "javascript";
            }
            if (shebang.contains("bash") || shebang.contains("/sh") || shebang.contains("zsh")) {
                return "bash";
            }
        }
        if (trimmed.starts_with("diff --git ") || (trimmed.starts_with("--- ") && text.contains("\n+++ "))) {
            return "diff";
        }
        return {};
    }

    namespace detail {

        language_entry const* find_language(language_id language) noexcept {
            if (language == language_id::cpp) {
                static std::string const    combined_query = std::string(query_c) + "\n" + query_cpp;
                static std::string const    combined_tags  = std::string(tags_c) + "\n" + tags_cpp;
                static language_entry const entry{
                  .id      = language_id::cpp,
                  .name    = "cpp",
                  .grammar = tree_sitter_cpp,
                  .query   = combined_query.c_str(),
                  .tags    = combined_tags.c_str(),
                };
                return &entry;
            }
            for (auto const& entry : kEntries) {
                if (entry.id == language) {
                    return &entry;
                }
            }
            return nullptr;
        }

    } // namespace detail

} // namespace dana::syntax
