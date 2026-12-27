#include "access.hpp"

#include <array>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana {

    namespace {

        struct named_access {
            std::string_view name;
            access           value;
        };

        constexpr std::array<named_access, 32> kAccessNames = {
          {
           {.name = "none", .value = access::none},
           {.name = "all", .value = access::all},
           {.name = "read_write", .value = access::read_write},
           {.name = "cwd", .value = access::cwd},
           {.name = "repo", .value = access::repo},
           {.name = "worktree", .value = access::worktree},
           {.name = "external", .value = access::external},
           {.name = "env", .value = access::env},
           {.name = "read", .value = access::read},
           {.name = "write", .value = access::write},
           {.name = "network", .value = access::network},
           {.name = "clipboard", .value = access::clipboard},
           {.name = "read_dir", .value = access::read_dir},
           {.name = "write_dir", .value = access::write_dir},
           {.name = "read_repo", .value = access::read_repo},
           {.name = "write_repo", .value = access::write_repo},
           {.name = "read_worktree", .value = access::read_worktree},
           {.name = "write_worktree", .value = access::write_worktree},
           {.name = "read_external", .value = access::read_external},
           {.name = "write_external", .value = access::write_external},
           {.name = "read_env", .value = access::read_env},
           {.name = "write_env", .value = access::write_env},
           {.name = "network_read", .value = access::network_read},
           {.name = "network_write", .value = access::network_write},
           {.name = "executable", .value = access::executable},
           {.name = "subagent", .value = access::subagent},
           {.name = "question", .value = access::question},
           {.name = "clipboard_read", .value = access::clipboard_read},
           {.name = "clipboard_write", .value = access::clipboard_write},
           {.name = "mcp", .value = access::mcp},
           {.name = "lsp", .value = access::lsp},
           {.name = "todo", .value = access::todo},
           },
        };

        bool is_atom(access const value) {
            return value == access::read_dir || value == access::write_dir || value == access::read_repo ||
                   value == access::write_repo || value == access::read_worktree || value == access::write_worktree ||
                   value == access::read_external || value == access::write_external || value == access::read_env ||
                   value == access::write_env || value == access::network_read || value == access::network_write ||
                   value == access::executable || value == access::subagent || value == access::question ||
                   value == access::clipboard_read || value == access::clipboard_write || value == access::mcp ||
                   value == access::lsp || value == access::todo;
        }

        std::string_view trim(std::string_view text) {
            while (!text.empty() && std::isspace(static_cast<std::uint8_t>(text.front())) != 0) {
                text.remove_prefix(1);
            }
            while (!text.empty() && std::isspace(static_cast<std::uint8_t>(text.back())) != 0) {
                text.remove_suffix(1);
            }
            return text;
        }

    } // namespace

    std::string to_string(access const value) {
        if (value == access::none) {
            return "none";
        }
        for (auto const& entry : kAccessNames) {
            if (entry.value == value && !is_atom(entry.value)) {
                return std::string(entry.name);
            }
        }
        std::string out;
        for (auto const& entry : kAccessNames) {
            if (!is_atom(entry.value) || !has(value, entry.value)) {
                continue;
            }
            if (!out.empty()) {
                out += '|';
            }
            out += entry.name;
        }
        return out.empty() ? std::string{"none"} : out;
    }

    std::optional<access> parse_access(std::string_view const text) {
        access      value = access::none;
        std::size_t begin = 0;
        bool        any   = false;
        while (begin <= text.size()) {
            auto const end = text.find_first_of(",|", begin);
            auto const part =
              trim(text.substr(begin, end == std::string_view::npos ? std::string_view::npos : end - begin));
            if (part.empty()) {
                return std::nullopt;
            }
            bool found = false;
            for (auto const& entry : kAccessNames) {
                if (entry.name == part) {
                    value |= entry.value;
                    found  = true;
                    any    = true;
                    break;
                }
            }
            if (!found) {
                return std::nullopt;
            }
            if (end == std::string_view::npos) {
                break;
            }
            begin = end + 1;
        }
        return any ? std::optional<access>{value} : std::nullopt;
    }

    access read_only_access(access const extras) noexcept {
        return access::read | access::executable | access::lsp | extras;
    }

    access access_for_action(std::string_view const action) noexcept {
        if (action == "read" || action == "files" || action == "grep" || action == "glob") {
            return access::read;
        }
        if (action == "edit" || action == "write" || action == "patch" || action == "nolint") {
            return access::write;
        }
        if (action == "shell" || action == "cli" || action == "run" || action == "clang-tidy") {
            return access::executable;
        }
        if (action == "webfetch" || action == "websearch") {
            return access::network_read;
        }
        if (action == "external_directory") {
            return access::external;
        }
        if (action == "subagent") {
            return access::subagent;
        }
        if (action == "question") {
            return access::question;
        }
        if (action == "clipboard" || action == "c.p") {
            return access::clipboard_read;
        }
        if (action == "c.c") {
            return access::clipboard_write;
        }
        if (action == "mcp") {
            return access::mcp;
        }
        if (action == "lsp" || action.starts_with("lsp.")) {
            return access::lsp;
        }
        if (auto const parsed = parse_access(action); parsed) {
            return *parsed;
        }
        return access::none;
    }

} // namespace dana
