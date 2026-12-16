#include "permission.hpp"

#include "access.hpp"
#include "ask_bridge.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <sstream>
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
            if (action == "read" || action == "write" || action == "edit" || action == "external_directory" ||
                action == "grep" || action == "glob")
            {
                return true;
            }
            return has(access_for_action(action), access::read | access::write | access::external);
        }

        // A rule action matches either the semantic action name (wildcard) or
        // an overlapping capability mask: `write` covers `edit`, `read` covers
        // `grep`, `executable` covers `shell`, and a capability atom such as
        // `network_read` matches the actions that include it.
        bool action_matches(std::string_view const pattern, std::string_view const action) {
            if (wildcard_match(pattern, action)) {
                return true;
            }
            auto const rule_access   = access_for_action(pattern);
            auto const action_access = access_for_action(action);
            return rule_access != access::none && action_access != access::none && covers(rule_access, action_access);
        }

        // A pattern made only of `*` and spaces matches every resource. The
        // target treats `*`, `**` and `* *` as universal; a mixed pattern such
        // as `*.cpp` is matched by the normal wildcard engine.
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

        // Expand a leading `~`, `~/`, `$HOME` or `$HOME/` in a configured rule.
        // Shell resources stay raw command text, so this is only applied to path
        // actions by `load_rules`.
        std::string expand_home(std::string_view pattern) {
            std::string_view rest;
            if (pattern == "~" || pattern == "$HOME") {
                rest = {};
            } else if (pattern.starts_with("~/")) {
                rest = pattern.substr(2);
            } else if (pattern.starts_with("$HOME/")) {
                rest = pattern.substr(6);
            } else {
                return std::string(pattern);
            }
            // NOLINTNEXTLINE(concurrency-mt-unsafe) -- config load is single-threaded.
            char const* home = std::getenv("HOME");
            if (home == nullptr || *home == '\0') {
                return std::string(pattern);
            }
            std::filesystem::path out{home};
            if (!rest.empty()) {
                out /= std::string(rest);
            }
            return out.string();
        }

        // Best-effort path tokens from a shell command: absolute paths, `..`
        // traversals and `--flag=path` values. Variables, `eval` and other
        // dynamic forms stay outside the analysis, which is why `shell` remains
        // a trust boundary even with this preflight.
        std::vector<std::string> shell_path_tokens(std::string_view command) {
            std::vector<std::string> out;
            std::string              current;
            auto const               flush = [&] {
                std::string token = std::move(current);
                current.clear();
                if (token.size() >= 2 &&
                    ((token.front() == '\'' && token.back() == '\'') || (token.front() == '"' && token.back() == '"')))
                {
                    token = token.substr(1, token.size() - 2);
                }
                if (token.empty() || token.contains("://")) {
                    return;
                }
                if (auto const equals = token.find('='); equals != std::string::npos && equals + 1 < token.size()) {
                    token = token.substr(equals + 1);
                }
                if (token.empty() || token.front() == '-') {
                    return;
                }
                bool const path_like =
                  token.front() == '/' || token.front() == '~' || token.starts_with("$HOME") || token == ".." ||
                  token.starts_with("../") || token.contains("/../") || token.ends_with("/..");
                if (path_like) {
                    out.push_back(std::move(token));
                }
            };
            for (std::size_t index = 0; index < command.size(); ++index) {
                char const value = command[index];
                if (value == '\'' || value == '"') {
                    char const quote = value;
                    current.push_back(value);
                    ++index;
                    while (index < command.size() && command[index] != quote) {
                        current.push_back(command[index]);
                        ++index;
                    }
                    if (index < command.size()) {
                        current.push_back(command[index]);
                    }
                    continue;
                }
                if (std::isspace(static_cast<unsigned char>(value)) != 0 || value == ';' || value == '|' ||
                    value == '&' || value == '(' || value == ')' || value == '<' || value == '>')
                {
                    flush();
                    continue;
                }
                current.push_back(value);
            }
            flush();
            return out;
        }

        // The saved pattern for an approved shell command: the program plus a
        // non-flag subcommand, then a wildcard (`git status --short` becomes
        // `git status *`). This keeps an "always" answer from covering every
        // command with the same program.
        std::string shell_prefix(std::string_view command) {
            std::vector<std::string> words;
            std::string              current;
            for (char const value : command) {
                if (std::isspace(static_cast<unsigned char>(value)) != 0) {
                    if (!current.empty()) {
                        words.push_back(std::move(current));
                        current.clear();
                    }
                } else {
                    current.push_back(value);
                }
            }
            if (!current.empty()) {
                words.push_back(std::move(current));
            }
            if (words.empty()) {
                return "*";
            }
            std::string prefix = words.front();
            if (words.size() >= 2 && !words[1].starts_with('-')) {
                prefix += ' ';
                prefix += words[1];
            }
            prefix += " *";
            return prefix;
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
        // separators too. `*` and `?` also cross `/`, matching the target's
        // whole-value wildcard; `path` only selects case folding.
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
                    if (go(next, k)) {
                        result = true;
                        break;
                    }
                }
            } else if (ti == text.size()) {
                result = false;
            } else if (pattern[pi] == '?') {
                result = go(pi + 1, ti + 1);
            } else {
                result = fold(pattern[pi], path) == fold(text[ti], path) && go(pi + 1, ti + 1);
            }
            cached = result ? 1 : 0;
            return result;
        };

        return go(0, 0);
    }

    struct detail::node {
        enum struct [[nodiscard]] kind : std::uint8_t {
            rules,
            override,
            fallback,
        };

        kind                        type = kind::rules;
        std::vector<rule>           rules;
        std::shared_ptr<node const> base;
        std::shared_ptr<node const> next;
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
                        if (action_matches(it->action, action) &&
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
        // The base policy is allow-all: routine work (edit, write, patch, shell,
        // subagent, question) must not prompt. Only sensitive resources are
        // narrowed, and the workspace boundary is enforced by the separate
        // `external_directory` preflight.
        std::vector<rule> rules{
          {                 .action = "*",             .resource = "*", .verdict = effect::allow},
          {              .action = "read",         .resource = "*.env",   .verdict = effect::ask},
          {              .action = "read",       .resource = "*.env.*",   .verdict = effect::ask},
          {              .action = "read", .resource = "*.env.example", .verdict = effect::allow},
          {.action = "external_directory",             .resource = "*",   .verdict = effect::ask},
        };
        if (read_only) {
            for (
              char const* action : {"edit", "write", "patch", "shell", "executable", "external_directory", "external"})
            {
                rules.push_back({.action = std::string(action), .resource = "*", .verdict = effect::deny});
            }
        }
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

    std::vector<rule> load_rules(std::filesystem::path const& path, std::string& error) {
        std::vector<rule> rules;
        if (path.empty()) {
            return rules;
        }
        std::ifstream file(path);
        if (!file) {
            return rules;
        }
        nlohmann::json parsed;
        try {
            file >> parsed;
        } catch (nlohmann::json::exception const& err) {
            error = path.string() + ": " + err.what();
            return {};
        }
        nlohmann::json const* list = nullptr;
        if (parsed.is_array()) {
            list = &parsed;
        } else if (parsed.is_object()) {
            auto const entry = parsed.find("permissions");
            if (entry == parsed.end() || !entry->is_array()) {
                error = path.string() + ": expected an array or {\"permissions\": [...]}";
                return {};
            }
            list = &*entry;
        } else {
            error = path.string() + ": expected an array or object";
            return {};
        }
        for (std::size_t index = 0; index < list->size(); ++index) {
            auto const&       item  = list->at(index);
            std::string const where = path.string() + ":" + std::to_string(index + 1);
            if (!item.is_object()) {
                error = where + ": rule must be an object";
                return {};
            }
            auto const action   = item.find("action");
            auto const resource = item.find("resource");
            auto const verdict  = item.find("effect");
            if (action == item.end() || !action->is_string() || resource == item.end() || !resource->is_string() ||
                verdict == item.end() || !verdict->is_string())
            {
                error = where + ": expected string action, resource and effect";
                return {};
            }
            std::string action_name   = action->get<std::string>();
            std::string resource_name = resource->get<std::string>();
            auto const  effect_name   = verdict->get<std::string>();
            effect      decision      = effect::ask;
            if (effect_name == "allow") {
                decision = effect::allow;
            } else if (effect_name == "ask") {
                decision = effect::ask;
            } else if (effect_name == "deny") {
                decision = effect::deny;
            } else {
                error = where + ": effect must be allow, ask or deny";
                return {};
            }
            // `write` and `patch` are the target's aliases for the `edit`
            // action; normalize them so a configured rule actually matches.
            if (action_name == "write" || action_name == "patch") {
                action_name = "edit";
            }
            if (has(access_for_action(action_name), access::read | access::write | access::external)) {
                resource_name = expand_home(resource_name);
            }
            rules.push_back(
              {.action = std::move(action_name), .resource = std::move(resource_name), .verdict = decision});
        }
        return rules;
    }

    std::filesystem::path user_permissions_path() {
        // NOLINTNEXTLINE(concurrency-mt-unsafe) -- config load is single-threaded.
        if (char const* xdg = std::getenv("XDG_CONFIG_HOME"); xdg != nullptr && *xdg != '\0') {
            return std::filesystem::path(xdg) / "prompt" / "permissions.json";
        }
        // NOLINTNEXTLINE(concurrency-mt-unsafe) -- config load is single-threaded.
        if (char const* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
            return std::filesystem::path(home) / ".config" / "prompt" / "permissions.json";
        }
        return {};
    }

    std::optional<std::string>
    external_boundary(std::string_view raw, std::filesystem::path const& root, std::filesystem::path const& cwd) {
        if (raw.empty() || root.empty() || raw == "-" || raw.contains("://")) {
            return std::nullopt;
        }
        // Standard streams are not workspace access.
        if (raw == "/dev/null" || raw == "/dev/stdout" || raw == "/dev/stderr" || raw == "/dev/tty") {
            return std::nullopt;
        }
        std::error_code       error_code;
        std::filesystem::path target{expand_home(raw)};
        if (target.is_relative()) {
            target = cwd / target;
        }
        auto const resolved = std::filesystem::weakly_canonical(target, error_code);
        if (error_code) {
            return std::nullopt;
        }
        auto const base = std::filesystem::weakly_canonical(root, error_code);
        if (error_code) {
            return std::nullopt;
        }
        auto const relative = resolved.lexically_relative(base);
        if (!relative.empty() && !relative.is_absolute()) {
            auto const first = relative.begin();
            if (first == relative.end() || *first != "..") {
                return std::nullopt;
            }
        }
        std::filesystem::path directory = resolved;
        std::error_code       status_ec;
        if (!std::filesystem::is_directory(resolved, status_ec)) {
            directory = resolved.parent_path();
        }
        if (directory.empty()) {
            directory = resolved;
        }
        return (directory / "*").string();
    }

    std::vector<std::string> external_boundaries_for_call(
      std::string_view             action,
      std::string_view             tool,
      nlohmann::json const&        input,
      std::filesystem::path const& root,
      std::filesystem::path const& cwd) {
        std::vector<std::string> out;
        auto const               add = [&](std::string_view raw) {
            auto boundary = external_boundary(raw, root, cwd);
            if (!boundary) {
                return;
            }
            if (std::ranges::find(out, *boundary) == out.end()) {
                out.push_back(std::move(*boundary));
            }
        };
        if (action == "shell" || tool == "shell" || tool == "cli" || tool == "run" || tool == "clang-tidy") {
            std::vector<std::string> commands;
            collect_strings(input, "command", commands);
            if (commands.empty()) {
                collect_strings(input, "COMMAND", commands);
            }
            if (commands.empty()) {
                collect_strings(input, "FILE", commands);
            }
            for (auto const& command : commands) {
                for (auto const& token : shell_path_tokens(command)) {
                    add(token);
                }
            }
            return out;
        }
        if (tool == "grep" || tool == "glob") {
            std::vector<std::string> paths;
            collect_strings(input, "path", paths);
            for (auto const& path : paths) {
                add(path);
            }
            return out;
        }
        if (action == "read" || action == "edit" || tool == "read" || tool == "edit" || tool == "write" ||
            tool == "patch" || tool == "files" || tool == "list" || tool == "nolint")
        {
            for (auto const& resource : resources_for(tool, input)) {
                add(resource);
            }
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
        if (tool == "shell" || tool == "cli" || tool == "run" || tool == "clang-tidy") {
            std::vector<std::string> commands;
            collect_strings(input, "command", commands);
            if (commands.empty()) {
                collect_strings(input, "COMMAND", commands);
            }
            if (commands.empty()) {
                collect_strings(input, "FILE", commands);
            }
            std::vector<std::string> out;
            out.reserve(commands.size());
            for (auto const& command : commands) {
                out.push_back(shell_prefix(command));
            }
            if (!out.empty()) {
                return out;
            }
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

    bool shell_input_is_read_only(nlohmann::json const& input) {
        auto const basename = [](std::string_view program) {
            auto const slash = program.find_last_of('/');
            return slash == std::string_view::npos ? program : program.substr(slash + 1);
        };

        std::vector<std::string> words;
        auto const               entry = input.find("command");
        if (entry != input.end()) {
            if (entry->is_string()) {
                // The `cli` tool receives one shell string, so split it into
                // words before looking at the program and its arguments.
                std::istringstream stream{entry->get_ref<std::string const&>()};
                std::string        word;
                while (stream >> word) {
                    words.push_back(std::move(word));
                }
            } else if (entry->is_array()) {
                for (auto const& value : *entry) {
                    if (value.is_string()) {
                        words.push_back(value.get<std::string>());
                    }
                }
            }
        }
        if (words.empty()) {
            return true;
        }

        auto const contains_word = [&](std::string_view wanted) {
            return std::ranges::any_of(words, [&](std::string const& word) {
                return word == wanted;
            });
        };

        std::string_view const                            program = basename(words.front());
        static constexpr std::array<std::string_view, 12> writers = {
          "rm",
          "rmdir",
          "mv",
          "cp",
          "mkdir",
          "touch",
          "tee",
          "dd",
          "truncate",
          "chmod",
          "chown",
          "patch",
        };
        if (std::ranges::find(writers, program) != writers.end()) {
            return false;
        }
        if (program == "sed" && contains_word("-i")) {
            return false;
        }
        if (program == "git") {
            static constexpr std::array<std::string_view, 9> readers = {
              "status",
              "diff",
              "log",
              "show",
              "rev-parse",
              "ls-files",
              "grep",
              "blame",
              "branch",
            };
            if (words.size() < 2) {
                return true;
            }
            return std::ranges::find(readers, std::string_view{words.at(1)}) != readers.end();
        }
        return true;
    }

} // namespace dana::permission
