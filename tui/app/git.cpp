#include "../../core/git.hpp"

#include "app.hpp"

namespace dana::tui {

    void app::refresh_git() {
        git_ = {};
        if (options_.cwd.empty()) {
            return;
        }
        try {
            if (!git::is_inside_worktree(options_.cwd)) {
                return;
            }
            git_.repo   = true;
            git_.branch = git::current_branch(options_.cwd);
            if (git_.branch.empty()) {
                git_.branch = "detached";
            }

            int               added     = 0;
            int               modified  = 0;
            int               deleted   = 0;
            int               untracked = 0;
            std::string const status    = git::status_short(options_.cwd);
            std::size_t       start     = 0;
            while (start < status.size()) {
                auto const        end = status.find('\n', start);
                std::string const line =
                  status.substr(start, end == std::string::npos ? std::string::npos : end - start);
                start = end == std::string::npos ? status.size() : end + 1;
                if (line.size() < 2) {
                    continue;
                }
                char const pos_x = line.at(0);
                char const pos_y = line.at(1);
                if (pos_x == '?' && pos_y == '?') {
                    ++untracked;
                } else if (pos_x == 'A' || pos_y == 'A') {
                    ++added;
                } else if (pos_x == 'D' || pos_y == 'D') {
                    ++deleted;
                } else {
                    ++modified;
                }
            }

            auto const add = [&](int count, char sign) {
                if (count <= 0) {
                    return;
                }
                if (!git_.changes.empty()) {
                    git_.changes.push_back(' ');
                }
                git_.changes.push_back(sign);
                git_.changes += std::to_string(count);
            };
            add(added, '+');
            add(modified, '~');
            add(deleted, '-');
            add(untracked, '?');
            if (git_.changes.empty()) {
                git_.changes = "clean";
            }

            std::string const log     = git::log_oneline(1, options_.cwd);
            auto const        eol     = log.find('\n');
            std::string       subject = log.substr(0, eol);
            // Drop the short hash so only the commit title remains.
            auto const space          = subject.find(' ');
            if (space != std::string::npos) {
                subject.erase(0, space + 1);
            }
            git_.subject = std::move(subject);
        } catch (...) {
            // A broken repository (or a libgit2 error) must never take down the
            // render loop; just show no git badge.
            git_ = {};
        }
    }

} // namespace dana::tui
