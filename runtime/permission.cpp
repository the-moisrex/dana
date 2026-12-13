#include "permission.hpp"

#include "ask_bridge.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::permission {

    namespace {

        constexpr bool case_insensitive_paths() {
#if defined(__APPLE__) || defined(_WIN32)
            return true;
#else
            return false;
#endif
        }

        bool is_path_action(std::string_view const action) {
            return action == "read" || action == "write" || action == "edit" || action == "external_directory" ||
                   action == "grep" || action == "glob";
        }

        // A pattern made only of `*` and spaces matches every resource. The
        // target treats `*`, `**` and `* *` as universal; a mixed pattern such
        // as `*.cpp` stays path-aware.
        bool is_universal_pattern(std::string_view pattern) {
            bool saw_star = false;
            for (char const value : pattern) {
                if (value == '*') {
                    saw_star = true;
                } else if (value != ' ') {
                    return false;
                }
            }
            return saw_star;
        }

        char fold(char value, bool path) {
            if (path && case_insensitive_paths()) {
                return static_cast<char>(std::tolower(static_cast<unsigned char>(value)));
            }
            return value;
        }

        void collect_strings(nlohmann::json const& input, std::string_view key, std::vector<std::string>& out) {
            auto const entry = input.find(std::string(key));
            if (entry == input.end()) {
                return;
            }
            if (entry->is_string()) {
                out.push_back(entry->get<std::string>());
            } else if (entry->is_array()) {
                for (auto const& item : *entry) {
                    if (item.is_string()) {
                        out.push_back(item.get<std::string>());
                    }
                }
            }
        }

    } // namespace

    std::string_view to_string(effect value) noexcept {
        switch (value) {
            case effect::allow: return "allow";
            case effect::ask: return "ask";
            case effect::deny: return "deny";
        }
        return "ask";
    }

    bool wildcard_match(std::string_view pattern, std::string_view text, bool path) {
        // A universal pattern means "any resource", so it matches across path
        // separators too. `*.cpp` stays path-aware.
        if (is_universal_pattern(pattern)) {
            return true;
        }
        std::size_t const rows = pattern.size() + 1;
        std::size_t const cols = text.size() + 1;
        // -1 unknown, 0 no, 1 yes. A flat buffer keeps the recursion cheap.
        std::vector<signed char> memo(rows * cols, -1);
        auto const               at = [&](std::size_t row, std::size_t col) -> signed char& {
            return memo[row * cols + col];
        };

        std::function<bool(std::size_t, std::size_t)> go = [&](std::size_t pi, std::size_t ti) -> bool {
            signed char& cached = at(pi, ti);
            if (cached != -1) {
                return cached == 1;
            }
            bool result = false;
            if (pi == pattern.size()) {
                result = ti == text.size();
            } else if (pattern[pi] == '*') {
                bool const        doubled = pi + 1 < pattern.size() && pattern[pi + 1] == '*';
                std::size_t const next    = pi + (doubled ? 2 : 1);
                for (std::size_t k = ti; k <= text.size(); ++k) {
                    if (!doubled && path && k > ti && text[k - 1] == '/') {
                        break;
                    }
                    if (go(next, k)) {
                        result = true;
                        break;
                    }
                }
            } else if (ti == text.size()) {
                result = false;
            } else if (pattern[pi] == '?') {
                result = !(path && text[ti] == '/') && go(pi + 1, ti + 1);
            } else {
                result = fold(pattern[pi], path) == fold(text[ti], path) && go(pi + 1, ti + 1);
            }
            cached = result ? 1 : 0;
            return result;
        };

        return go(0, 0);
    }

    struct detail::node {
        enum struct kind : std::uint8_t {
            rules,
            override,
            fallback,
        };

        kind                                type = kind::rules;
        std::vector<rule>                   rules;
        std::shared_ptr<detail::node const> base;
        std::shared_ptr<detail::node const> next;
    };

    namespace {

        decision
        evaluate_node(detail::node const& node, std::string_view action, std::string_view resource, bool path) {
            switch (node.type) {
                case detail::node::kind::rules: {
                    decision out;
                    out.action   = std::string(action);
                    out.resource = std::string(resource);
                    for (auto it = node.rules.rbegin(); it != node.rules.rend(); ++it) {
                        if (wildcard_match(it->action, action) &&
                            wildcard_match(it->resource, resource, path || is_path_action(action)))
                        {
                            out.verdict  = it->verdict;
                            out.matched  = true;
                            out.resource = it->resource;
                            out.matched_rules.push_back(*it);
                            break;
                        }
                    }
                    if (!out.matched) {
                        out.verdict  = effect::ask;
                        out.resource = "*";
                    }
                    return out;
                }
                case detail::node::kind::override: {
                    if (node.next != nullptr) {
                        auto next = evaluate_node(*node.next, action, resource, path);
                        if (next.matched) {
                            return next;
                        }
                    }
                    return node.base != nullptr ? evaluate_node(*node.base, action, resource, path) : decision{};
                }
                case detail::node::kind::fallback: {
                    auto base = node.base != nullptr ? evaluate_node(*node.base, action, resource, path) : decision{};
                    if (base.verdict != effect::ask) {
                        return base;
                    }
                    if (node.next != nullptr) {
                        auto secondary = evaluate_node(*node.next, action, resource, path);
                        if (secondary.matched) {
                            return secondary;
                        }
                    }
                    return base;
                }
            }
            return {};
        }

    } // namespace

    policy::policy() : root_(std::make_shared<detail::node const>()) {}

    policy::policy(std::shared_ptr<detail::node const> root) : root_(std::move(root)) {}

    policy::~policy() = default;

    policy::policy(policy const&) = default;

    policy& policy::operator=(policy const&) = default;

    policy::policy(policy&&) noexcept = default;

    policy& policy::operator=(policy&&) noexcept = default;

    policy policy::from_rules(std::vector<rule> rules) {
        auto root   = std::make_shared<detail::node>();
        root->type  = detail::node::kind::rules;
        root->rules = std::move(rules);
        return policy{std::move(root)};
    }

    policy policy::override_with(policy base, policy next) {
        auto root  = std::make_shared<detail::node>();
        root->type = detail::node::kind::override;
        root->base = std::move(base.root_);
        root->next = std::move(next.root_);
        return policy{std::move(root)};
    }

    policy policy::fallback(policy base, policy secondary) {
        auto root  = std::make_shared<detail::node>();
        root->type = detail::node::kind::fallback;
        root->base = std::move(base.root_);
        root->next = std::move(secondary.root_);
        return policy{std::move(root)};
    }

    decision policy::evaluate(std::string_view action, std::string_view resource) const {
        return evaluate_node(*root_, action, resource, false);
    }

    decision policy::evaluate_all(std::string_view action, std::span<std::string const> resources) const {
        // No resources means there is nothing to deny: the effect lattice over
        // an empty set is `allow`. This matches the target's `evaluateAll`.
        if (resources.empty()) {
            decision out;
            out.action  = std::string(action);
            out.verdict = effect::allow;
            return out;
        }
        // The lattice is deny > ask > allow: evaluate every resource and keep
        // the strictest verdict.
        decision worst;
        worst.action    = std::string(action);
        worst.verdict   = effect::allow;
        auto const rank = [](effect value) {
            switch (value) {
                case effect::deny: return 2;
                case effect::ask: return 1;
                case effect::allow: return 0;
            }
            return 0;
        };
        for (auto const& resource : resources) {
            auto current = evaluate(action, resource);
            if (current.verdict == effect::deny) {
                return current;
            }
            if (rank(current.verdict) > rank(worst.verdict) ||
                (rank(current.verdict) == rank(worst.verdict) && !worst.matched))
            {
                worst = current;
            }
        }
        return worst;
    }

    outcome assert_request(
      policy const&                              subject,
      request const&                             req,
      ask_fn const&                              ask,
      bool                                       yes,
      std::function<void(request const&)> const& on_always) {
        decision const evaluated = subject.evaluate_all(req.action, req.resources);
        outcome        out;
        out.verdict = evaluated.verdict;
        if (evaluated.verdict == effect::deny) {
            out.approved = false;
            return out;
        }
        if (evaluated.verdict == effect::allow) {
            out.approved = true;
            return out;
        }
        if (yes) {
            out.approved = true;
            return out;
        }
        if (!ask) {
            out.approved = false;
            out.feedback = "tool call needs approval but no approval channel is available";
            return out;
        }
        reply const answer = ask(req);
        if (answer.kind == reply_kind::reject) {
            out.approved = false;
            out.feedback = answer.feedback;
            return out;
        }
        out.approved = true;
        if (answer.kind == reply_kind::always && on_always) {
            on_always(req);
        }
        return out;
    }

    policy default_agent_policy(bool read_only) {
        std::vector<rule> rules;
        auto              allow = [&](std::string_view action) {
            rules.push_back({std::string(action), "*", effect::allow});
        };
        for (
          char const* action :
          {"read", "grep", "glob", "list", "files", "webfetch", "websearch", "skill", "question", "todowrite", "lsp"})
        {
            allow(action);
        }
        auto ask = [&](std::string_view action) {
            rules.push_back({std::string(action), "*", effect::ask});
        };
        for (char const* action : {"edit", "write", "patch", "shell", "external_directory", "subagent"}) {
            ask(action);
        }
        if (read_only) {
            for (char const* action : {"edit", "write", "patch", "shell", "external_directory"}) {
                rules.push_back({std::string(action), "*", effect::deny});
            }
        }
        // No catch-all: an unmatched action already asks, and a trailing
        // `{"*","*",ask}` would override every allow above (last match wins).
        return policy::from_rules(std::move(rules));
    }

    policy with_saved_grants(policy base, std::span<rule const> grants) {
        if (grants.empty()) {
            return base;
        }
        std::vector<rule> rules(grants.begin(), grants.end());
        return policy::fallback(std::move(base), policy::from_rules(std::move(rules)));
    }

    policy override_with(policy base, std::vector<rule> rules) {
        if (rules.empty()) {
            return base;
        }
        return policy::override_with(std::move(base), policy::from_rules(std::move(rules)));
    }

    bool allows(policy const& subject, std::string_view action, std::string_view resource) {
        return subject.evaluate(action, resource).verdict == effect::allow;
    }

    outcome assert_not_denied(policy const& subject, request const& req) {
        decision const evaluated = subject.evaluate_all(req.action, req.resources);
        outcome        out;
        out.verdict = evaluated.verdict;
        if (evaluated.verdict == effect::deny) {
            out.approved = false;
            out.feedback = "tool call denied by permission policy";
            return out;
        }
        out.approved = true;
        return out;
    }

    std::string_view action_for(std::string_view tool, std::string_view declared) noexcept {
        return declared.empty() ? tool : declared;
    }

    std::vector<std::string> resources_for(std::string_view tool, nlohmann::json const& input) {
        std::vector<std::string> out;
        if (!input.is_object()) {
            out.emplace_back(tool);
            return out;
        }
        if (tool == "shell" || tool == "cli" || tool == "run" || tool == "clang-tidy") {
            collect_strings(input, "command", out);
            if (out.empty()) {
                collect_strings(input, "COMMAND", out);
            }
            if (out.empty()) {
                collect_strings(input, "FILE", out);
            }
        } else if (tool == "webfetch" || tool == "read_url") {
            collect_strings(input, "url", out);
        } else if (tool == "websearch") {
            collect_strings(input, "query", out);
        } else if (tool == "grep" || tool == "glob") {
            // The search pattern is the permission subject; the directory is
            // metadata. This matches the target's `resources: [input.pattern]`.
            collect_strings(input, "pattern", out);
            if (out.empty()) {
                collect_strings(input, "path", out);
            }
        } else if (tool == "subagent") {
            collect_strings(input, "agent", out);
        } else if (tool == "todo" || tool == "todowrite" || tool == "question") {
            // These tools act on the session, not a path: `*` is the resource
            // and the save pattern, as in the target.
            out.emplace_back("*");
        } else if (tool == "patch") {
            // A patch names its files in the diff headers, not a `path` field.
            auto const text = input.find("patchText");
            if (text != input.end() && text->is_string()) {
                std::string const& diff  = text->get_ref<std::string const&>();
                std::size_t        start = 0;
                while (start < diff.size()) {
                    auto const             newline = diff.find('\n', start);
                    std::string_view const line{diff.data() + start,
                                                (newline == std::string::npos ? diff.size() : newline) - start};
                    if (line.starts_with("+++ ") || line.starts_with("--- ")) {
                        std::string path{line.substr(4)};
                        if (path.size() > 2 && (path.starts_with("a/") || path.starts_with("b/"))) {
                            path = path.substr(2);
                        }
                        if (path != "/dev/null" && !path.empty()) {
                            out.push_back(std::move(path));
                        }
                    }
                    if (newline == std::string::npos) {
                        break;
                    }
                    start = newline + 1;
                }
            }
        } else {
            for (char const* key : {"path", "file", "FILE", "files", "target"}) {
                collect_strings(input, key, out);
            }
        }
        if (out.empty()) {
            out.emplace_back(tool);
        }
        return out;
    }

    std::vector<std::string> site(std::string_view url) {
        // The origin before the first `/`, `\`, `?` or `#`, so an "always"
        // answer covers the site without covering every URL. A URL with
        // credentials or whitespace in its authority saves only itself.
        std::size_t const scheme = url.find("://");
        if (scheme == std::string_view::npos || !url.starts_with("http")) {
            return {std::string(url)};
        }
        std::size_t const authority = scheme + 3;
        std::size_t       end       = url.size();
        for (std::size_t index = authority; index < url.size(); ++index) {
            char const value = url.at(index);
            if (value == '@' || value == ' ' || value == '\t' || value == '\n' || value == '\r') {
                return {std::string(url)};
            }
            if (value == '/' || value == '\\' || value == '?' || value == '#') {
                end = index;
                break;
            }
        }
        if (end == authority) {
            return {std::string(url)};
        }
        std::string const origin{url.substr(0, end)};
        return {origin, origin + "/*"};
    }

    std::vector<std::string> save_for(std::string_view tool, nlohmann::json const& input) {
        if (tool == "webfetch" || tool == "read_url") {
            std::vector<std::string> urls;
            collect_strings(input, "url", urls);
            if (!urls.empty()) {
                std::vector<std::string> out;
                for (auto const& url : urls) {
                    auto const origin = site(url);
                    out.insert(out.end(), origin.begin(), origin.end());
                }
                return out;
            }
        }
        if (tool == "read" || tool == "grep" || tool == "glob" || tool == "websearch" || tool == "todo" ||
            tool == "todowrite" || tool == "question" || tool == "skill")
        {
            return {"*"};
        }
        return resources_for(tool, input);
    }

    reply tty_ask(request const& req) {
        // A chain child talks to the editor through the parent instead of the
        // terminal it shares with the TUI.
        if (ask_bridge::available()) {
            return ask_bridge::ask_permission(req);
        }
        std::FILE* tty = std::fopen("/dev/tty", "r+");
        if (tty == nullptr) {
            return {reply_kind::reject, "tool call needs approval but no terminal is available; pass --yes\n"};
        }
        std::string display;
        for (auto const& resource : req.resources) {
            if (!display.empty()) {
                display += ", ";
            }
            display += resource;
        }
        std::fprintf(tty,
                     "prompt: allow %s?\n  %s\n[y]es / [n]o / [a]lways / [d]eny > ",
                     std::string(req.action).c_str(),
                     display.c_str());
        std::fflush(tty);
        std::array<char, 64> line{};
        bool const           read = std::fgets(line.data(), static_cast<int>(line.size()), tty) != nullptr;
        std::fclose(tty);
        if (!read) {
            return {reply_kind::reject, "tool call cancelled\n"};
        }
        char const answer = static_cast<char>(std::tolower(static_cast<unsigned char>(line[0])));
        if (answer == 'y') {
            return {reply_kind::once, {}};
        }
        if (answer == 'a') {
            return {reply_kind::always, {}};
        }
        if (answer == 'd') {
            return {reply_kind::reject, "denied for this session\n"};
        }
        return {reply_kind::reject, "tool call cancelled\n"};
    }

} // namespace dana::permission
