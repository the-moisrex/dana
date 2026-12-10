#include "fs.hpp"

#include <cstdlib>
#include <string>
#include <unistd.h>

namespace dana::fs {

    std::optional<std::filesystem::path> find_git_root(std::filesystem::path const& start) {
        auto current = start;
        while (true) {
            auto git_dir = current / ".git";
            if (std::filesystem::exists(git_dir)) {
                return current;
            }
            auto parent = current.parent_path();
            if (parent == current || parent.empty()) {
                break;
            }
            current = parent;
        }
        return std::nullopt;
    }

    std::filesystem::path relative_path(std::filesystem::path const&                file,
                                        std::optional<std::filesystem::path> const& git_root) {
        try {
            if (git_root && std::filesystem::exists(*git_root)) {
                return std::filesystem::relative(file, *git_root);
            }
            return std::filesystem::relative(file, std::filesystem::current_path());
        } catch (...) {
            return file.filename();
        }
    }

    std::optional<std::filesystem::path> self_path() {
        std::error_code ec;
        auto            exe = std::filesystem::read_symlink("/proc/self/exe", ec);
        if (ec) {
            return std::nullopt;
        }
        return exe;
    }

    std::filesystem::path bin_tool(std::string_view                            name,
                                   std::filesystem::path const&                exe_path,
                                   std::optional<std::filesystem::path> const& git_root) {
        std::error_code       ec;
        std::filesystem::path bare(name);

        auto is_tool = [&](std::filesystem::path const& p) {
            return std::filesystem::is_regular_file(p, ec) &&
                   ((std::filesystem::status(p, ec).permissions() & std::filesystem::perms::owner_exec) !=
                    std::filesystem::perms::none);
        };
        // Test each candidate as it is produced (in search order) instead of
        // building the whole list first: the common case finds the tool in the
        // first directory and never walks the cwd.
        auto in_dir = [&](std::filesystem::path const& dir) -> std::optional<std::filesystem::path> {
            if (dir.empty()) {
                return std::nullopt;
            }
            auto candidate = dir / bare;
            if (is_tool(candidate)) {
                return candidate;
            }
            return std::nullopt;
        };

        if (!exe_path.empty()) {
            auto const exe_dir = exe_path.parent_path();
            if (auto hit = in_dir(exe_dir)) {
                return *hit; // installed layout: prompt sits in bin/
            }
            if (auto hit = in_dir(exe_dir.parent_path().parent_path() / "bin")) {
                return *hit; // build layout: .../prompts/build/prompt
            }
        }
        if (git_root) {
            if (auto hit = in_dir(*git_root / "bin")) {
                return *hit;
            }
        }
        // Walk up from cwd (covers running from a repo subdirectory when the
        // executable lives elsewhere, e.g. installed).
        auto dir = std::filesystem::current_path(ec);
        for (std::size_t i = 0; i < 8 && !dir.empty(); ++i) {
            if (auto hit = in_dir(dir / "bin")) {
                return *hit;
            }
            auto parent = dir.parent_path();
            if (parent == dir) {
                break;
            }
            dir = parent;
        }
        // Fall back to PATH, resolved to an absolute path: callers may invoke the
        // tool through an interpreter (`python3 <tool>`), where a bare name would
        // be opened relative to the cwd instead of searched on PATH.
        if (char const* path_env = std::getenv("PATH")) {
            std::string const path_str(path_env);
            std::size_t       start = 0;
            while (start <= path_str.size()) {
                auto const        end = path_str.find(':', start);
                std::string const entry =
                  path_str.substr(start, end == std::string::npos ? std::string::npos : end - start);
                if (!entry.empty()) {
                    std::filesystem::path const cand = std::filesystem::path(entry) / bare;
                    if (is_tool(cand)) {
                        return std::filesystem::absolute(cand, ec);
                    }
                }
                if (end == std::string::npos) {
                    break;
                }
                start = end + 1;
            }
        }
        // Last resort: let the shell resolve it via PATH.
        return bare;
    }

    namespace {

        // Helper to retrieve the current user's home directory path
        std::string_view get_home_dir() noexcept {
            static std::string const home = []() -> std::string {
#if defined(_WIN32)
                if (char const* userprofile = std::getenv("USERPROFILE"); userprofile && *userprofile) {
                    return userprofile;
                }
                char const* drive = std::getenv("HOMEDRIVE");
                char const* path  = std::getenv("HOMEPATH");
                if (drive && path) {
                    return std::string(drive) + path;
                }
                return {};
#else
                if (char const* home_env = std::getenv("HOME"); home_env && *home_env) {
                    return home_env;
                }
                return {};
#endif
            }();

            return home;
        }

        // Adjusts index forward so we never slice in the middle of a UTF-8 multi-byte sequence
        // (UTF-8 continuation bytes have bits: 10xxxxxx)
        constexpr std::size_t align_utf8(std::string_view s, std::size_t idx) noexcept {
            while (idx < s.size() && (static_cast<unsigned char>(s[idx]) & 0xC0) == 0x80) {
                ++idx;
            }
            return idx;
        }

    } // namespace

    std::string short_path(std::string_view const path, std::size_t const limit) {
        if (limit == 0) {
            return {};
        }

        // 1. Replace home directory prefix with '~' if applicable
        std::string      replaced_path;
        std::string_view effective_path = path;

        if (std::string_view const home = get_home_dir(); !home.empty() && effective_path.starts_with(home)) {
            // Ensure exact boundary match: e.g. /home/user or /home/user/...
            if (effective_path.size() == home.size()) {
                effective_path = "~";
            } else if (effective_path[home.size()] == '/'
#if defined(_WIN32)
                       || effective_path[home.size()] == '\\'
#endif
            )
            {
                replaced_path.reserve(1 + (effective_path.size() - home.size()));
                replaced_path.push_back('~');
                replaced_path.append(effective_path.substr(home.size()));
                effective_path = replaced_path;
            }
        }

        // 2. If it already fits the limit, return as-is
        if (effective_path.size() <= limit) {
            return std::string(effective_path);
        }

        // 3. Truncate with ellipsis "…" (U+2026, 3 bytes in UTF-8)
        // If limit == 1, there is only enough space for the ellipsis character.
        constexpr std::string_view kEllipsis = "…"; // UTF-8: "\342\200\246"
        if (limit <= 1) {
            return std::string(kEllipsis);
        }

        // Ellipsis counts as 1 visual character width
        std::size_t const suffix_len = limit - 1;
        std::size_t       start_idx  = effective_path.size() - suffix_len;
        start_idx                    = align_utf8(effective_path, start_idx);

        std::string result;
        result.reserve(kEllipsis.size() + (effective_path.size() - start_idx));
        result.append(kEllipsis);
        result.append(effective_path.substr(start_idx));

        return result;
    }


} // namespace dana::fs
