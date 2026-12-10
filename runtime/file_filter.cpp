#include "file_filter.hpp"

#include "../core/git.hpp"
#include "../core/glob.hpp"
#include "../core/process.hpp"

#include <algorithm>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace dana {

    namespace fs_std = std::filesystem;

    namespace {

        // Split a newline-separated fact into its non-empty entries.
        std::vector<std::string> split_lines(std::string_view value) {
            std::vector<std::string> out;
            std::size_t              start = 0;
            while (start <= value.size()) {
                std::size_t const      end   = value.find('\n', start);
                std::string_view const piece = value.substr(start, end == std::string_view::npos ? end : end - start);
                if (!piece.empty()) {
                    out.emplace_back(piece);
                }
                if (end == std::string_view::npos) {
                    break;
                }
                start = end + 1;
            }
            return out;
        }

        std::string join_lines(text::string_views lines) {
            std::string out;
            for (auto const& line : lines) {
                out += line;
                out += '\n';
            }
            return out;
        }

        // Parse `keys::included_files`: groups separated by a blank line, patterns
        // inside a group separated by a newline.
        std::vector<std::vector<std::string>> split_groups(std::string_view value) {
            std::vector<std::vector<std::string>> groups;
            std::size_t                           start = 0;
            while (start <= value.size()) {
                std::size_t const sep   = value.find("\n\n", start);
                std::size_t const end   = sep == std::string_view::npos ? value.size() : sep;
                auto              group = split_lines(value.substr(start, end - start));
                if (!group.empty()) {
                    groups.push_back(std::move(group));
                }
                if (sep == std::string_view::npos) {
                    break;
                }
                start = sep + 2;
            }
            return groups;
        }

        // Serialize groups: each group's patterns newline-separated, groups separated
        // by one extra blank line.
        std::string join_groups(std::vector<std::vector<std::string>> const& groups) {
            std::string out;
            for (std::size_t i = 0; i < groups.size(); ++i) {
                if (i != 0) {
                    out += '\n';
                }
                for (auto const& pattern : groups[i]) {
                    out += pattern;
                    out += '\n';
                }
            }
            return out;
        }

        // The absolute, lexically normalized form of `path` (never touches the disk).
        fs_std::path absolute_normal(fs_std::path const& path) {
            std::error_code ec;
            auto            absolute = fs_std::absolute(path, ec);
            if (ec) {
                return path.lexically_normal();
            }
            return absolute.lexically_normal();
        }

        bool is_under(fs_std::path const& path, fs_std::path const& root) {
            if (root.empty()) {
                return false;
            }
            auto const rel = path.lexically_relative(root);
            if (rel.empty()) {
                return path == root;
            }
            auto const first = rel.begin();
            return first != rel.end() && *first != "..";
        }

        // True when any path component of `relative` equals `name`.
        bool has_component(std::string_view relative, std::string_view name) {
            std::size_t start = 0;
            while (start <= relative.size()) {
                std::size_t const      end = relative.find('/', start);
                std::string_view const piece =
                  relative.substr(start, end == std::string_view::npos ? end : end - start);
                if (piece == name) {
                    return true;
                }
                if (end == std::string_view::npos) {
                    break;
                }
                start = end + 1;
            }
            return false;
        }

        // The file list git would show: tracked plus untracked-but-not-ignored files.
        std::optional<std::vector<fs_std::path>> git_listing(fs_std::path const& git_root) {
            try {
                std::vector<fs_std::path> files;
                for (auto const& entry : dana::git::all_files(git_root.string())) {
                    files.emplace_back(git_root / entry);
                }
                return files;
            } catch (...) {
                return std::nullopt;
            }
        }

        // A native recursive walk, used outside a repository or when git cannot list.
        void walk_files(fs_std::path const& base, std::vector<fs_std::path>& out) {
            std::error_code                            ec;
            fs_std::recursive_directory_iterator       it(base, fs_std::directory_options::skip_permission_denied, ec);
            fs_std::recursive_directory_iterator const end;
            if (ec) {
                return;
            }

            while (it != end) {
                auto const& path = it->path();
                if (it->is_directory(ec) && path.filename().string().starts_with('.')) {
                    it.disable_recursion_pending();
                    it.increment(ec);
                    continue;
                }
                if (!ec && it->is_regular_file(ec)) {
                    out.push_back(path);
                }
                it.increment(ec);
            }
        }

        std::vector<fs_std::path> parse_picked(std::string_view output, fs_std::path const& base) {
            std::vector<fs_std::path> picked;
            std::size_t               start = 0;
            while (start <= output.size()) {
                std::size_t const      end  = output.find('\n', start);
                std::string_view const line = output.substr(start, end == std::string_view::npos ? end : end - start);
                if (!line.empty()) {
                    fs_std::path path{std::string(line)};
                    picked.push_back(path.is_absolute() ? path : base / path);
                }
                if (end == std::string_view::npos) {
                    break;
                }
                start = end + 1;
            }
            return picked;
        }

    } // namespace

    file_filter file_filter::from(facts const& prior, environment const& env) {
        file_filter filter;
        filter.git_root_ = env.git_root;
        if (auto const value = prior.get(keys::excluded_files)) {
            filter.exclude_ = split_lines(*value);
        }
        if (auto const value = prior.get(keys::included_files)) {
            filter.include_groups_ = split_groups(*value);
        }
        if (auto const value = prior.get(keys::file_root); value && !value->empty()) {
            filter.root_ = fs_std::path{*value};
        }
        return filter;
    }

    bool file_filter::matches(fs_std::path const& path, std::vector<std::string> const& patterns) const {
        if (patterns.empty()) {
            return false;
        }

        auto const        absolute = absolute_normal(path);
        std::string const abs      = absolute.generic_string();
        std::string const base     = absolute.filename().generic_string();

        std::string rel_git;
        if (!git_root_.empty()) {
            rel_git = absolute.lexically_relative(git_root_).generic_string();
        }
        std::string rel_root;
        if (!root_.empty()) {
            rel_root = absolute.lexically_relative(root_).generic_string();
        }

        for (auto const& raw : patterns) {
            std::string_view pattern = raw;
            while (!pattern.empty() && pattern.back() == '/') {
                pattern.remove_suffix(1);
            }
            if (pattern.empty()) {
                continue;
            }

            if (glob::match(pattern, abs) || glob::match(pattern, base)) {
                return true;
            }
            if (!rel_git.empty() && glob::match(pattern, rel_git)) {
                return true;
            }
            if (!rel_root.empty() && glob::match(pattern, rel_root)) {
                return true;
            }

            // A literal pattern also names a directory: everything below it is out,
            // and a bare name matches a directory component anywhere in the path.
            if (!glob::has_wildcard(pattern)) {
                std::string const literal(pattern);
                if (abs == literal || abs.starts_with(literal + "/")) {
                    return true;
                }
                if (!rel_git.empty() && (rel_git == literal || rel_git.starts_with(literal + "/"))) {
                    return true;
                }
                if (!rel_root.empty() && (rel_root == literal || rel_root.starts_with(literal + "/"))) {
                    return true;
                }
                if (pattern.find('/') == std::string_view::npos &&
                    (has_component(rel_git, pattern) || has_component(abs, pattern)))
                {
                    return true;
                }
            }
        }
        return false;
    }

    bool file_filter::excluded(fs_std::path const& path) const {
        return matches(path, exclude_);
    }

    bool file_filter::included(fs_std::path const& path) const {
        if (include_groups_.empty()) {
            return true;
        }
        for (auto const& group : include_groups_) {
            if (!matches(path, group)) {
                return false;
            }
        }
        return true;
    }

    bool file_filter::selected(fs_std::path const& path) const {
        return included(path) && !excluded(path);
    }

    file_filter file_filter::with(text::string_views includes, text::string_views excludes) const {
        file_filter copy = *this;

        std::vector<std::string> group;
        for (auto const pattern : includes) {
            if (!pattern.empty() && std::ranges::find(group, pattern) == group.end()) {
                group.emplace_back(pattern);
            }
        }
        if (!group.empty()) {
            copy.include_groups_.push_back(std::move(group));
        }

        for (auto const pattern : excludes) {
            if (!pattern.empty() && std::ranges::find(copy.exclude_, pattern) == copy.exclude_.end()) {
                copy.exclude_.emplace_back(pattern);
            }
        }
        return copy;
    }

    file_filter file_filter::without_includes() const {
        file_filter copy = *this;
        copy.include_groups_.clear();
        return copy;
    }

    std::optional<fs_std::path> file_filter::resolve(environment const& env, std::string_view arg) const {
        if (!root_.empty()) {
            fs_std::path const input{std::string(arg)};
            if (!input.is_absolute()) {
                auto const      candidate = (root_ / input).lexically_normal();
                std::error_code ec;
                auto const      status = fs_std::status(candidate, ec);
                if (!ec && (fs_std::is_regular_file(status) || fs_std::is_directory(status))) {
                    return candidate;
                }
            }
        }
        return resolve_input_file(env, arg);
    }

    std::vector<fs_std::path> file_filter::candidates() const {
        std::vector<fs_std::path> files;

        auto const base = !root_.empty() ? root_ : (!git_root_.empty() ? git_root_ : fs_std::current_path());

        bool listed = false;
        if (!git_root_.empty() && (root_.empty() || is_under(root_, git_root_))) {
            if (auto listing = git_listing(git_root_)) {
                listed = true;
                for (auto& file : *listing) {
                    if (!root_.empty() && !is_under(file.lexically_normal(), root_)) {
                        continue;
                    }
                    if (!selected(file)) {
                        continue;
                    }
                    files.push_back(std::move(file));
                }
            }
        }
        if (!listed) {
            std::vector<fs_std::path> walked;
            walk_files(base, walked);
            for (auto& file : walked) {
                if (!selected(file)) {
                    continue;
                }
                files.push_back(std::move(file));
            }
        }

        std::ranges::sort(files);
        files.erase(std::unique(files.begin(), files.end()), files.end());
        return files;
    }

    std::vector<fs_std::path> file_filter::directories() const {
        auto const base = !root_.empty() ? root_ : (!git_root_.empty() ? git_root_ : fs_std::current_path());

        std::vector<fs_std::path> dirs{base};
        for (auto const& file : candidates()) {
            auto dir = file.parent_path();
            while (!dir.empty() && is_under(dir, base)) {
                dirs.push_back(dir);
                if (dir == base) {
                    break;
                }
                auto const parent = dir.parent_path();
                if (parent == dir) {
                    break;
                }
                dir = parent;
            }
        }

        std::ranges::sort(dirs);
        dirs.erase(std::unique(dirs.begin(), dirs.end()), dirs.end());
        return dirs;
    }

    std::vector<std::string> file_filter::rg_globs() const {
        std::vector<std::string> globs;
        for (auto const& raw : exclude_) {
            std::string pattern = "!" + raw;
            if (pattern.back() == '/') {
                pattern += "**";
            }
            globs.push_back(std::move(pattern));
        }
        return globs;
    }

    std::vector<std::string> file_filter::grep_excludes() const {
        std::vector<std::string> flags;
        for (auto const& raw : exclude_) {
            std::string_view pattern = raw;
            while (!pattern.empty() && pattern.back() == '/') {
                pattern.remove_suffix(1);
            }
            if (pattern.empty() || pattern.find('/') != std::string_view::npos) {
                continue;
            }
            flags.push_back("--exclude=" + std::string(pattern));
            if (!glob::has_wildcard(pattern)) {
                flags.push_back("--exclude-dir=" + std::string(pattern));
            }
        }
        return flags;
    }

    std::vector<std::string> file_filter::rg_includes() const {
        // Positive engine globs are only safe when every pattern is expressible
        // with ripgrep's glob semantics. A path glob such as `src/*` would not
        // cross `/` the way `glob::match` does, and emitting only some patterns
        // would drop the files the skipped ones should have allowed, so fall back
        // to no positive globs (the in-process `selected()` still filters).
        std::vector<std::string> patterns;
        for (auto const& group : include_groups_) {
            for (auto const& raw : group) {
                std::string pattern = raw;
                while (!pattern.empty() && pattern.back() == '/') {
                    pattern.pop_back();
                }
                if (pattern.empty() || pattern.front() == '/') {
                    continue;
                }
                if (glob::has_wildcard(pattern) && pattern.find('/') != std::string::npos) {
                    return {};
                }
                patterns.push_back(std::move(pattern));
            }
        }

        std::vector<std::string> globs;
        for (auto const& pattern : patterns) {
            globs.push_back(pattern);
            if (!glob::has_wildcard(pattern)) {
                globs.push_back(pattern + "/**");
                if (pattern.find('/') == std::string::npos) {
                    globs.push_back("**/" + pattern);
                    globs.push_back("**/" + pattern + "/**");
                }
            }
        }
        std::ranges::sort(globs);
        globs.erase(std::unique(globs.begin(), globs.end()), globs.end());
        return globs;
    }

    std::vector<std::string> file_filter::grep_includes() const {
        // GNU grep's --include matches basenames only. Emit the flags only when
        // every pattern is a basename glob or a literal filename; any other
        // pattern makes the whole set inexpressible (a partial set would exclude
        // files the skipped patterns should have allowed).
        std::vector<std::string> patterns;
        for (auto const& group : include_groups_) {
            for (auto const& raw : group) {
                std::string_view pattern = raw;
                while (!pattern.empty() && pattern.back() == '/') {
                    pattern.remove_suffix(1);
                }
                if (pattern.empty() || pattern.front() == '/' || pattern.find('/') != std::string_view::npos) {
                    return {};
                }
                if (!glob::has_wildcard(pattern) && pattern.find('.') == std::string_view::npos) {
                    return {}; // could be a bare directory name
                }
                patterns.emplace_back(pattern);
            }
        }

        std::vector<std::string> flags;
        for (auto const& pattern : patterns) {
            flags.push_back("--include=" + pattern);
        }
        std::ranges::sort(flags);
        flags.erase(std::unique(flags.begin(), flags.end()), flags.end());
        return flags;
    }

    std::string file_filter::filter_diff(std::string_view diff) const {
        if (!has_patterns()) {
            return std::string(diff);
        }
        return dana::git::filter_diff(diff, [this](std::string_view path) {
            return selected(git_root_.empty() ? fs_std::path{std::string(path)} : git_root_ / std::string(path));
        });
    }

    std::string file_filter::exclude_fact(text::string_views patterns) const {
        std::vector<std::string> merged = exclude_;
        for (auto const& pattern : patterns) {
            if (pattern.empty()) {
                continue;
            }
            if (std::ranges::find(merged, pattern) == merged.end()) {
                merged.emplace_back(pattern);
            }
        }
        return join_lines(merged);
    }

    std::string file_filter::include_fact(text::string_views patterns) const {
        std::vector<std::vector<std::string>> groups = include_groups_;
        std::vector<std::string>              group;
        for (auto const pattern : patterns) {
            if (!pattern.empty() && std::ranges::find(group, pattern) == group.end()) {
                group.emplace_back(pattern);
            }
        }
        if (!group.empty()) {
            groups.push_back(std::move(group));
        }
        return join_groups(groups);
    }

    std::string display_path(environment const& env, fs_std::path const& path) {
        auto const base     = !env.git_root.empty() ? env.git_root : fs_std::current_path();
        auto const absolute = absolute_normal(path);
        if (is_under(absolute, base)) {
            return absolute.lexically_relative(base).generic_string();
        }
        return absolute.generic_string();
    }

    std::vector<fs_std::path> select_files(environment const& env, file_filter const& filter) {
        // No interactive picker when stdin is not a terminal: the ACP agent/TUI
        // stages its context on stdin, so fzf would either hang or scribble over
        // the TUI. The caller then reports "no files selected".
        if (!process::picker_available()) {
            return {};
        }

        auto const  base = !env.git_root.empty() ? env.git_root : fs_std::current_path();
        std::string input;
        for (auto const& file : filter.candidates()) {
            input += display_path(env, file);
            input += '\n';
        }

        auto const result = process::run_command({"fzf", "-m"}, input);
        return parse_picked(result.stdout_data, base);
    }

    std::vector<fs_std::path> select_directories(environment const& env, file_filter const& filter) {
        if (!process::picker_available()) {
            return {};
        }

        auto const  base = !env.git_root.empty() ? env.git_root : fs_std::current_path();
        std::string input;
        for (auto const& dir : filter.directories()) {
            input += display_path(env, dir);
            input += '\n';
        }

        auto const result = process::run_command({"fzf", "-m"}, input);
        return parse_picked(result.stdout_data, base);
    }

} // namespace dana
