#include "../../core/state.hpp"
#include "../text.hpp"
#include "../ui/fuzzy.hpp"
#include "app.hpp"
#include "detail/chain.hpp"
#include "detail/formatting.hpp"

namespace dana::tui {

    namespace {

        constexpr std::size_t kCompletionBufferSize = 4096;

        constexpr int kCompletionDetailWidth = 60;

        constexpr std::size_t kMaxCompletions = 8;

    } // namespace

    void app::load_files() {
        if (files_loaded_) {
            return;
        }
        files_loaded_ = true;

        namespace fs = std::filesystem;
        std::error_code error_code;
        fs::path const  root = fs::current_path(error_code);
        if (error_code) {
            return;
        }

        constexpr std::size_t kMaxFiles = 2000;
        constexpr int         kMaxDepth = 6;

        std::vector<std::pair<fs::path, int>> queue;
        queue.emplace_back(root, 0);
        std::vector<std::string> out;

        while (!queue.empty() && out.size() < kMaxFiles) {
            auto [dir, depth] = std::move(queue.back());
            queue.pop_back();

            std::error_code              dir_ec;
            fs::directory_iterator const iter(dir, fs::directory_options::skip_permission_denied, dir_ec);
            if (dir_ec) {
                continue;
            }
            for (auto const& item : iter) {
                std::error_code   entry_ec;
                std::string const name = item.path().filename().string();
                if (item.is_directory(entry_ec)) {
                    if (name == ".git" || name == "build" || name == "build-debug" || name == "node_modules" ||
                        name == ".cache" || name == "target" || name == ".tmp")
                    {
                        continue;
                    }
                    if (depth < kMaxDepth) {
                        queue.emplace_back(item.path(), depth + 1);
                    }
                    continue;
                }
                if (!item.is_regular_file(entry_ec)) {
                    continue;
                }
                std::error_code rel_ec;
                auto const      rel = fs::relative(item.path(), root, rel_ec);
                if (rel_ec) {
                    continue;
                }
                out.push_back(rel.generic_string());
                if (out.size() >= kMaxFiles) {
                    break;
                }
            }
        }

        std::ranges::sort(out);
        files_ = std::move(out);
    }

    void app::load_line_completions(std::string_view current, std::vector<std::string> const& prior) {
        // Chain completion is answered by the engine's whole-line mode, the same
        // `prompt --complete-line` the shell calls. Prompt names, a prompt's own
        // flags and its positional operands (skills, files, …) all come from one
        // place, so the TUI and the shell can never drift apart. The TUI has no
        // engine headers, so it asks the binary.
        std::string cmdline =
          detail::shell_quote(acp::find_prompt_binary()) + " --complete-line " + detail::shell_quote(current);
        for (auto const& token : prior) {
            cmdline += ' ';
            cmdline += detail::shell_quote(token);
        }
        cmdline += " 2>/dev/null";

        // NOLINTNEXTLINE(bugprone-command-processor, cert-env33-c)
        std::FILE* const pipe = ::popen(cmdline.c_str(), "r");
        if (pipe == nullptr) {
            return;
        }

        std::array<char, kCompletionBufferSize> buffer{};
        while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr) {
            std::string line(buffer.data());
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
                line.pop_back();
            }
            std::size_t const separator   = line.find('\t');
            std::string       value       = separator == std::string::npos ? line : line.substr(0, separator);
            auto const        description = separator == std::string::npos ? std::string{} : line.substr(separator + 1);
            if (value.empty()) {
                continue;
            }
            completions_.push_back(completion_item{
              .label  = std::move(value),
              .detail = detail::clip_to_width(description, kCompletionDetailWidth),
              .insert = {},
            });
            completions_.back().insert = completions_.back().label;
        }
        (void) ::pclose(pipe);

        if (!completions_.empty()) {
            completion_source_ = completion_source::line;
            if (!current.empty() && current.front() == '.') {
                completion_title_ = "prompts";
            } else if (!current.empty() && (current.front() == '+' || current.front() == '-')) {
                completion_title_ = "options";
            } else {
                completion_title_ = "arguments";
            }
        }
    }

    void app::refresh_completions() {
        completions_.clear();
        completion_source_ = completion_source::none;
        completion_title_.clear();
        completion_index_ = 0;

        std::string const& text   = composer_.text();
        std::size_t const  cursor = composer_.cursor();
        if (cursor > text.size() || cursor == 0) {
            return;
        }

        // The token under the cursor: everything between the surrounding
        // whitespace, so accepting a completion replaces the whole word.
        std::size_t start = cursor;
        while (start > 0) {
            char const character = text.at(start - 1);
            if (character == ' ' || character == '\t' || character == '\n' || character == '\r') {
                break;
            }
            --start;
        }
        std::size_t end = cursor;
        while (end < text.size()) {
            char const character = text.at(end);
            if (character == ' ' || character == '\t' || character == '\n' || character == '\r') {
                break;
            }
            ++end;
        }

        completion_start_ = start;
        completion_end_   = end;

        std::string const token = text.substr(start, cursor - start);

        if (!token.empty() && token.front() == '/') {
            // Slash commands only make sense at the start of a line.
            std::size_t pos = start;
            while (pos > 0 && (text.at(pos - 1) == ' ' || text.at(pos - 1) == '\t')) {
                --pos;
            }
            bool const line_start = pos == 0 || text.at(pos - 1) == '\n';
            if (!line_start) {
                return;
            }

            completion_source_                                 = completion_source::command;
            completion_title_                                  = "commands";
            std::string const                            query = token.substr(1);
            std::vector<std::pair<int, completion_item>> ranked;
            for (auto const& cmd : commands_) {
                std::string const slug   = detail::command_slug(cmd.label);
                auto const        result = fuzzy_match(slug, query);
                if (result.matched) {
                    ranked.emplace_back(result.score,
                                        completion_item{.label = cmd.label, .detail = cmd.hint, .insert = "/" + slug});
                }
            }
            std::ranges::sort(ranked, [](auto const& lhs, auto const& rhs) {
                return lhs.first > rhs.first;
            });
            for (auto const& [score, item] : ranked) {
                (void) score;
                completions_.push_back(item);
                if (completions_.size() >= kMaxCompletions) {
                    break;
                }
            }
            return;
        }

        if (!token.empty() && token.front() == '@') {
            // `@file` is a TUI affordance, not part of the chain grammar.
            load_files();
            completion_source_                                 = completion_source::file;
            completion_title_                                  = "files";
            std::string const                            query = token.substr(1);
            std::vector<std::pair<int, completion_item>> ranked;
            for (auto const& file : files_) {
                auto const result = fuzzy_match(file, query);
                if (result.matched) {
                    ranked.emplace_back(result.score,
                                        completion_item{.label = file, .detail = {}, .insert = "@" + file});
                }
            }
            std::ranges::sort(ranked, [](auto const& lhs, auto const& rhs) {
                return lhs.first > rhs.first;
            });
            for (auto const& [score, item] : ranked) {
                (void) score;
                completions_.push_back(item);
                if (completions_.size() >= kMaxCompletions) {
                    break;
                }
            }
            return;
        }

        // Provider mode composes a chat message, not a chain: only the TUI's own
        // `/command` and `@file` shortcuts apply.
        if (!provider_.empty()) {
            return;
        }

        // Every other position is a chain position. Hand the engine the tokens
        // typed before the cursor and let it decide whether this is a step name,
        // a flag or an operand of the open prompt — exactly as the shell does.
        std::vector<std::string> const prior = detail::chain_tokens(std::string_view(text).substr(0, start));

        // Only ask the engine when the line really is a chain. Spawning it for
        // every keystroke of an ordinary note would make the composer lag; an
        // explicit step (`.name`/`-name`) or a flag/step token is the signal.
        bool const chain_position =
          (!token.empty() && (token.front() == '.' || token.front() == '-' || token.front() == '+')) ||
          (!prior.empty() && !prior.front().empty() && (prior.front().front() == '.' || prior.front().front() == '-'));
        if (!chain_position) {
            return;
        }

        load_line_completions(token, prior);

        if (completions_.empty()) {
            completion_source_ = completion_source::none;
            completion_title_.clear();
        }
    }

    void app::apply_completion() {
        if (completions_.empty()) {
            return;
        }
        int const   index  = std::clamp(completion_index_, 0, static_cast<int>(completions_.size()) - 1);
        std::string insert = completions_.at(static_cast<std::size_t>(index)).insert;
        if (completion_source_ == completion_source::command || completion_source_ == completion_source::line) {
            // A directory candidate keeps the path open for the next segment.
            bool const directory = completion_source_ == completion_source::line &&
                                   completions_.at(static_cast<std::size_t>(index)).detail == "directory";
            if (!directory) {
                insert += ' ';
            }
        }
        composer_.replace_range(completion_start_, completion_end_, insert);
        dismiss_completions();
    }

    void app::dismiss_completions() {
        completions_.clear();
        completion_source_ = completion_source::none;
        completion_title_.clear();
        completion_index_ = 0;
    }

} // namespace dana::tui
