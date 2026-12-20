#include "fs.hpp"

#include "strings.hpp"

#include <cstddef>
#include <cstdlib>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>
#include <cstdint>

#if defined(_WIN32)
#    include <filesystem>
#    include <limits>
#    include <windows.h>
#elif defined(__APPLE__)
#    include <cstdint>
#    include <mach-o/dyld.h>
#elif defined(__FreeBSD__) || defined(__DragonFly__)
#    include <sys/sysctl.h>
#    include <sys/types.h>
#elif defined(__linux__) || defined(__NetBSD__) || defined(__sun)
#    include <unistd.h>
#endif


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

    std::string_view guess_mime(std::string_view const name) noexcept try {
        using text::lower;

        auto const        dot = name.rfind('.');
        std::string const ext = dot == std::string_view::npos ? std::string{} : lower(name.substr(dot + 1));
        if (ext == "txt" || ext == "md" || ext == "markdown" || ext == "rst") {
            return "text/plain";
        }
        if (ext == "json" || ext == "jsonl") {
            return "application/json";
        }
        if (ext == "html" || ext == "htm") {
            return "text/html";
        }
        if (ext == "css") {
            return "text/css";
        }
        if (ext == "csv") {
            return "text/csv";
        }
        if (ext == "js" || ext == "mjs") {
            return "text/javascript";
        }
        if (ext == "ts") {
            return "text/typescript";
        }
        if (ext == "py") {
            return "text/x-python";
        }
        if (ext == "c") {
            return "text/x-c";
        }
        if (ext == "h" || ext == "hpp" || ext == "hh") {
            return "text/x-c++";
        }
        if (ext == "cpp" || ext == "cc" || ext == "cxx") {
            return "text/x-c++";
        }
        if (ext == "sh" || ext == "bash") {
            return "text/x-shellscript";
        }
        if (ext == "xml") {
            return "application/xml";
        }
        if (ext == "yaml" || ext == "yml") {
            return "application/yaml";
        }
        if (ext == "pdf") {
            return "application/pdf";
        }
        if (ext == "png") {
            return "image/png";
        }
        if (ext == "jpg" || ext == "jpeg") {
            return "image/jpeg";
        }
        if (ext == "gif") {
            return "image/gif";
        }
        if (ext == "webp") {
            return "image/webp";
        }
        if (ext == "svg") {
            return "image/svg+xml";
        }
        if (ext == "mp3") {
            return "audio/mpeg";
        }
        if (ext == "mp4") {
            return "video/mp4";
        }
        if (ext == "zip") {
            return "application/zip";
        }
        if (ext == "gz" || ext == "tgz") {
            return "application/gzip";
        }
        return "application/octet-stream";
    } catch (...) {
        return "application/octet-stream";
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
                return *hit; // build layout: .../tools/build/prompt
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
            while (idx < s.size() && (static_cast<std::uint8_t>(s[idx]) & 0xC0) == 0x80) {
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

    namespace {

        [[nodiscard]] std::string read_self_binary() {
#if defined(_WIN32)
            std::wstring   buffer(MAX_PATH, L'\0');
            constexpr auto max_api_size = (std::numeric_limits<DWORD>::max)();

            for (;;) {
                auto const capacity = static_cast<DWORD>(buffer.size());
                auto const length   = ::GetModuleFileNameW(nullptr, buffer.data(), capacity);
                if (length == 0) [[unlikely]] {
                    return {};
                }
                if (length < capacity) {
                    buffer.resize(length);
                    auto const utf8 = std::filesystem::path{buffer}.u8string();
                    return std::string(utf8.begin(), utf8.end());
                }
                if (capacity > max_api_size / 2) [[unlikely]] {
                    return {};
                }
                buffer.resize(buffer.size() * 2);
            }
#elif defined(__APPLE__)
            constexpr std::uint32_t initial_capacity = 1024;
            auto                    capacity         = initial_capacity;
            std::string             buffer(capacity, '\0');

            if (::_NSGetExecutablePath(buffer.data(), &capacity) != 0) {
                if (capacity <= buffer.size()) [[unlikely]] {
                    return {};
                }
                buffer.resize(capacity);
                if (::_NSGetExecutablePath(buffer.data(), &capacity) != 0) [[unlikely]] {
                    return {};
                }
            }
            buffer.resize(buffer.find('\0'));
            return buffer;
#elif defined(__FreeBSD__) || defined(__DragonFly__)
            int                    mib[]      = {CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1};
            constexpr unsigned int mib_length = 4;
            std::size_t            size       = 0;

            if (::sysctl(mib, mib_length, nullptr, &size, nullptr, 0) != 0 || size == 0) [[unlikely]] {
                return {};
            }
            std::string buffer(size, '\0');
            if (::sysctl(mib, mib_length, buffer.data(), &size, nullptr, 0) != 0) [[unlikely]] {
                return {};
            }
            buffer.resize(size);
            if (!buffer.empty() && buffer.back() == '\0') {
                buffer.pop_back();
            }
            return buffer;
#elif defined(__linux__) || defined(__NetBSD__) || defined(__sun)
#    if defined(__NetBSD__)
            constexpr auto proc_link = "/proc/curproc/exe";
#    elif defined(__sun)
            constexpr auto proc_link = "/proc/self/path/a.out";
#    else
            constexpr auto proc_link = "/proc/self/exe";
#    endif
            constexpr std::size_t initial_capacity = 1024;
            std::string           buffer(initial_capacity, '\0');

            for (;;) {
                auto const length = ::readlink(proc_link, buffer.data(), buffer.size());
                if (length <= 0) [[unlikely]] {
                    return {};
                }
                auto const size = static_cast<std::size_t>(length);
                if (size < buffer.size()) {
                    buffer.resize(size);
                    return buffer;
                }
                if (buffer.size() > buffer.max_size() / 2) [[unlikely]] {
                    return {};
                }
                buffer.resize(buffer.size() * 2);
            }
#else
            return {};
#endif
        }

    } // namespace

    /**
     * The ONLY 2 Edge Cases to Keep in Mind
     *
     * 1. **Destruction Order During Program Termination (Static Deinitialization)**
     *   * If another global/static object stores this `std::string_view` and tries to access it in its destructor
     *     **after `path` has already been destructed**, you hit *dangling pointer / undefined behavior*.
     *   * *Rule of thumb*: If a global/static object needs to outlive `main()` or access this in its destructor, have
     *     it store an **owning `std::string`**, not a view.
     *
     * 2. **Dynamically Unloading Shared Libraries (`dlclose` / `FreeLibrary`)**
     *    * If `self_binary()` is compiled into a shared library (`.so` or `.dll`) that you explicitly unload via
     *     `dlclose()` / `FreeLibrary()`, the static string memory is unmapped. Any `std::string_view` held by the host
     *      executable pointing into that unloaded library becomes invalid.
     *   * If it is compiled directly into the main executable (or a shared library that stays loaded until exit), this
     *     is not an issue.
     */
    [[nodiscard]] std::string_view self_binary() noexcept {
        static auto const path = [] noexcept -> std::string {
            try {
                std::string resolved                      = read_self_binary();
                // Rebuilding or reinstalling a running binary unlinks its image
                // and writes a new file at the same path. Linux then reports the
                // executable as "... (deleted)", which cannot be exec'd even
                // though the path resolves again. Prefer the live file; if the
                // path is really gone, fall back to PATH ("prompt").
                constexpr std::string_view deleted_suffix = " (deleted)";
                std::error_code            exists_error;
                if (resolved.ends_with(deleted_suffix) && !std::filesystem::exists(resolved, exists_error)) {
                    resolved.resize(resolved.size() - deleted_suffix.size());
                    if (!std::filesystem::exists(resolved, exists_error)) {
                        return {};
                    }
                }
                return resolved;
            } catch (...) {
                // Keep the public API non-throwing, including on allocation failure.
                return {};
            }
        }();

        if (path.empty()) [[unlikely]] {
            return "prompt";
        }
        return {path.data(), path.size()};
    }

    std::string file_stamp(std::string_view const path) {
        std::error_code err;
        auto const      size = std::filesystem::file_size(path, err);
        if (err) [[unlikely]] {
            return {};
        }
        auto const mtime = std::filesystem::last_write_time(path, err);
        if (err) [[unlikely]] {
            return {};
        }
        return std::to_string(size) + ":" + std::to_string(mtime.time_since_epoch().count());
    }

    std::string path_key(std::string_view const path) {
        std::error_code err;
        auto const      canonical = std::filesystem::weakly_canonical(path, err);
        return err ? std::string(path) : canonical.string();
    }

} // namespace dana::fs
