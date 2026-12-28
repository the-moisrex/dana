#include "title.hpp"

#include "../core/strings.hpp"
#include "chaining.hpp"
#include "tool_registry.hpp"

#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana {

    namespace {

        [[nodiscard]] bool is_actor_name(std::string_view name) {
            return name == "reply" || name.starts_with("ai.") || name.starts_with("chat.");
        }

        // Join a `.note` invocation's operands, dropping its flags and the value
        // of `--head`.
        [[nodiscard]] std::string note_text(text::string_views args) {
            std::string out;
            bool        skip_next = false;
            for (auto const arg : args) {
                if (skip_next) {
                    skip_next = false;
                    continue;
                }
                if (arg == "--head" || arg == "--input-head") {
                    skip_next = true;
                    continue;
                }
                if (arg == "--prepend" || arg == "-p" || arg.starts_with("--head=") || arg.starts_with("--input-head="))
                {
                    continue;
                }
                if (!out.empty()) {
                    out += ' ';
                }
                out.append(arg);
            }
            return out;
        }

    } // namespace

    std::vector<std::string> tokenize_chain(std::string_view text) {
        std::vector<std::string> tokens;
        std::string              current;
        bool                     in_single = false;
        bool                     in_double = false;
        bool                     escaped   = false;
        bool                     have      = false;
        for (char const ch : text) {
            if (escaped) {
                current += ch;
                escaped  = false;
                have     = true;
                continue;
            }
            if (in_double && ch == '\\') {
                escaped = true;
                continue;
            }
            if (!in_double && ch == '\'') {
                in_single = !in_single;
                have      = true;
                continue;
            }
            if (!in_single && ch == '"') {
                in_double = !in_double;
                have      = true;
                continue;
            }
            if (!in_single && !in_double && std::isspace(static_cast<std::uint8_t>(ch)) != 0) {
                if (have) {
                    tokens.push_back(std::move(current));
                    current.clear();
                    have = false;
                }
                continue;
            }
            current += ch;
            have     = true;
        }
        if (have) {
            tokens.push_back(std::move(current));
        }
        return tokens;
    }

    std::string truncate_title(std::string_view text, std::size_t const max) {
        std::string out;
        out.reserve(text.size());
        bool pending_space = false;
        for (char const ch : text) {
            if (text::is_space(ch)) {
                if (!out.empty()) {
                    pending_space = true;
                }
                continue;
            }
            if (pending_space) {
                out           += ' ';
                pending_space  = false;
            }
            out += ch;
        }
        if (out.size() <= max) {
            return out;
        }
        std::size_t cut = out.rfind(' ', max);
        if (cut == std::string::npos || cut == 0) {
            cut = max;
        }
        out.resize(cut);
        while (!out.empty() && out.back() == ' ') {
            out.pop_back();
        }
        out += "…";
        return out;
    }

    std::string humanize_tool_name(std::string_view name) {
        if (!name.empty() && name.front() == '.') {
            name.remove_prefix(1);
        }
        std::string out;
        out.reserve(name.size());
        bool capitalize = true;
        for (char const ch : name) {
            if (ch == '.' || ch == '_' || ch == '-') {
                if (!out.empty() && out.back() != ' ') {
                    out += ' ';
                }
                continue;
            }
            if (capitalize) {
                out        += static_cast<char>(std::toupper(static_cast<std::uint8_t>(ch)));
                capitalize  = false;
            } else {
                out += ch;
            }
        }
        if (out == "Ai" || out.starts_with("Ai ")) {
            out.replace(0, 2, "AI");
        }
        return out;
    }

    std::string_view first_title_operand(text::string_views const                      args,
                                         std::initializer_list<std::string_view> const value_flags) {
        bool skip_next = false;
        for (auto const arg : args) {
            if (skip_next) {
                skip_next = false;
                continue;
            }
            if (arg.starts_with('.')) {
                continue;
            }
            bool handled = false;
            for (auto const flag : value_flags) {
                if (arg == flag) {
                    skip_next = true;
                    handled   = true;
                    break;
                }
                if (arg.size() > flag.size() && arg.starts_with(flag) && arg.at(flag.size()) == '=') {
                    handled = true;
                    break;
                }
            }
            if (handled || arg.starts_with('-') || arg.starts_with('+')) {
                continue;
            }
            return arg;
        }
        return {};
    }

    std::string_view last_title_operand(text::string_views const                      args,
                                        std::initializer_list<std::string_view> const value_flags) {
        std::string_view last;
        bool             skip_next = false;
        for (auto const arg : args) {
            if (skip_next) {
                skip_next = false;
                continue;
            }
            if (arg.starts_with('.')) {
                continue;
            }
            bool handled = false;
            for (auto const flag : value_flags) {
                if (arg == flag) {
                    skip_next = true;
                    handled   = true;
                    break;
                }
                if (arg.size() > flag.size() && arg.starts_with(flag) && arg.at(flag.size()) == '=') {
                    handled = true;
                    break;
                }
            }
            if (handled || arg.starts_with('-') || arg.starts_with('+')) {
                continue;
            }
            last = arg;
        }
        return last;
    }

    std::string_view title_flag_value(text::string_views const args, std::string_view const flag) {
        for (std::size_t index = 0; index < args.size(); ++index) {
            auto const arg = args[index];
            if (arg == flag) {
                return index + 1 < args.size() ? args[index + 1] : std::string_view{};
            }
            if (arg.size() > flag.size() && arg.starts_with(flag) && arg.at(flag.size()) == '=') {
                return arg.substr(flag.size() + 1);
            }
        }
        return {};
    }

    std::string title_basename(std::string_view const path) {
        std::string_view trimmed = path;
        while (!trimmed.empty() && trimmed.back() == '/') {
            trimmed.remove_suffix(1);
        }
        auto const slash = trimmed.rfind('/');
        if (slash != std::string_view::npos) {
            trimmed.remove_prefix(slash + 1);
        }
        return std::string(trimmed);
    }

    std::string offline_title(std::string_view const submission, environment const& env, facts const& prior) {
        std::string_view const trimmed = text::trim_view(submission);
        if (trimmed.empty()) {
            return {};
        }
        std::vector<std::string> const tokens = tokenize_chain(trimmed);
        if (tokens.empty()) {
            return {};
        }
        // A submission that does not start with a `.prompt` is ordinary prose
        // (the chain runner wraps it as `.note`). Keep the historical behavior
        // of dropping leading flags and stopping at a later chain token.
        if (tokens.front().size() <= 1 || tokens.front().front() != '.') {
            return truncate_title(text::title_from_input(trimmed));
        }

        std::vector<std::string_view> argv;
        argv.reserve(tokens.size() + 1);
        argv.emplace_back("prompt");
        for (auto const& token : tokens) {
            argv.emplace_back(token);
        }
        chain_result const chain = parse_chain(argv, all_tools());
        if (!chain.error.empty()) {
            // An unknown leading `.name` may still carry prose after it
            // (`.chat explain the thing`); otherwise humanize the name.
            if (std::string const fallback = text::title_from_input(trimmed); !fallback.empty()) {
                return truncate_title(fallback);
            }
            return truncate_title(humanize_tool_name(tokens.front()));
        }

        std::string note_title;
        std::string last_callback;
        std::string sink_name;
        std::string first_name;
        for (auto const& invocation : chain.invocations) {
            if (first_name.empty()) {
                first_name = std::string(invocation.name);
            }
            if (invocation.name == "note") {
                if (std::string text = note_text(text::string_views(invocation.args)); !text.empty()) {
                    note_title = std::move(text);
                }
                continue;
            }
            tool_descriptor const* const descriptor = find_tool(invocation.name);
            if (descriptor != nullptr && descriptor->title_fn != nullptr) {
                tool_title_context const context{
                  .args  = text::string_views(invocation.args),
                  .env   = &env,
                  .prior = &prior,
                };
                try {
                    if (std::string title = descriptor->title_fn(context); !title.empty()) {
                        last_callback = std::move(title);
                    }
                } catch (...) {
                    // A title hint must never break title generation.
                    continue;
                }
            }
            if (is_actor_name(invocation.name) || (descriptor != nullptr && descriptor->role == chain_role::sink)) {
                sink_name = std::string(invocation.name);
            }
        }

        if (!note_title.empty()) {
            return truncate_title(note_title);
        }
        if (!last_callback.empty()) {
            return truncate_title(last_callback);
        }
        if (!sink_name.empty()) {
            return truncate_title(humanize_tool_name(sink_name));
        }
        if (!first_name.empty()) {
            return truncate_title(humanize_tool_name(first_name));
        }
        return {};
    }

} // namespace dana
