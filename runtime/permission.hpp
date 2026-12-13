#pragma once

// Semantic permission policy.
//
// A tool is not a command name: it is an action on a resource. `read` touches a
// path, `shell` runs a command string, `webfetch` opens a URL. This module owns
// the `(action, resource, effect)` rule model and the composition algebra the
// agent loop evaluates before a tool runs:
//
//   Policy = rules(ruleset)
//          | override(base, next)      // next wins where it matches
//          | fallback(base, secondary) // secondary settles `ask` only
//
// Evaluation is last-match-wins inside a ruleset, and multiple resources combine
// under `deny > ask > allow`. Saved approvals are a *fallback* layer: they can
// settle an `ask`, never widen a `deny` or override an `allow`.
//
// The module is pure logic plus one TTY prompt; the durable store lives in
// `core/state` and the transport adapters supply their own ask callback.

#include <cstdint>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dana::permission {

    enum struct [[nodiscard]] effect : std::uint8_t {
        allow,
        ask,
        deny,
    };

    [[nodiscard]] std::string_view to_string(effect value) noexcept;

    struct [[nodiscard]] rule {
        std::string action;
        std::string resource;
        effect      verdict = effect::ask;
    };

    // One permission request. `resources` is what the call touches; `save` is
    // what an "always" answer persists (often the same list, sometimes a
    // wildcard pattern).
    struct [[nodiscard]] request {
        // todo: I do not like this design; also why action is a string?
        std::string              action;
        std::vector<std::string> resources;
        std::vector<std::string> save;
        std::string              message;
    };

    struct [[nodiscard]] decision {
        effect      verdict = effect::ask;
        bool        matched = false;
        std::string action;
        std::string resource;
        // The rules that matched, for diagnostics and the approval prompt.
        std::vector<rule> matched_rules;
    };

    // Wildcard match: `*` any run, `?` one character, `**` any run including
    // path separators. With `path`, `*` does not cross `/` and matching is
    // case-insensitive on case-insensitive platforms.
    [[nodiscard]] bool wildcard_match(std::string_view pattern, std::string_view text, bool path = false);

    namespace detail {
        struct node;
    } // namespace detail

    class [[nodiscard]] policy {
      public:
        // An empty ruleset: every request asks.
        policy();
        ~policy();
        policy(policy const&);
        policy& operator=(policy const&);
        policy(policy&&) noexcept;
        policy& operator=(policy&&) noexcept;

        [[nodiscard]] static policy from_rules(std::vector<rule> rules);
        [[nodiscard]] static policy override_with(policy base, policy next);
        [[nodiscard]] static policy fallback(policy base, policy secondary);

        [[nodiscard]] decision evaluate(std::string_view action, std::string_view resource) const;
        [[nodiscard]] decision evaluate_all(std::string_view action, std::span<std::string const> resources) const;

      private:
        explicit policy(std::shared_ptr<detail::node const> root);
        std::shared_ptr<detail::node const> root_;
    };

    enum struct [[nodiscard]] reply_kind : std::uint8_t {
        once,
        always,
        reject,
    };

    struct [[nodiscard]] reply {
        reply_kind  kind = reply_kind::reject;
        std::string feedback;
    };

    // The transport's approval callback. A CLI installs a TTY prompt; ACP sends
    // `session/request_permission`; an unattended run rejects.
    using ask_fn = std::function<reply(request const&)>;

    struct [[nodiscard]] outcome {
        effect verdict  = effect::ask;
        bool   approved = false;
        // Set when the user rejected with feedback; the caller may surface it.
        std::string feedback;
    };

    // Evaluate `req` and, on `ask`, call `ask`. `yes` turns an ask into a
    // one-shot approval (never a deny). `on_always` persists the save patterns
    // when the reply is `always`.
    [[nodiscard]] outcome assert_request(
      policy const&                              subject,
      request const&                             req,
      ask_fn const&                              ask,
      bool                                       yes       = false,
      std::function<void(request const&)> const& on_always = {});

    // The default agent policy: read-only inspection is allowed, mutation and
    // shell ask, and everything else asks. `read_only` turns mutation and shell
    // into hard denies (a plan agent still has its own predicate as well).
    [[nodiscard]] policy default_agent_policy(bool read_only = false);

    // Compose saved "always" grants as a fallback over `base`: a grant settles
    // an ask, never a deny or an allow.
    [[nodiscard]] policy with_saved_grants(policy base, std::span<rule const> grants);

    // Compose an agent's own ruleset over the default policy. The agent layer
    // uses this to widen a read-only default for tools its predicate already
    // guards (for example, read-only `cli` commands).
    [[nodiscard]] policy override_with(policy base, std::vector<rule> rules);

    // The semantic action a tool asserts: its declared action, else its name.
    [[nodiscard]] std::string_view action_for(std::string_view tool, std::string_view declared) noexcept;

    // The resources a call touches, derived from its JSON input. Path-like tools
    // return their paths; `shell` returns the command string; `webfetch` the URL;
    // `websearch` the query; anything else falls back to the tool name.
    [[nodiscard]] std::vector<std::string> resources_for(std::string_view tool, nlohmann::json const& input);

    // The patterns an "always" answer should persist. Most tools save their
    // resources; path searches and universal tools save `*`, `webfetch` saves
    // the site origin, and `subagent` saves the target agent.
    [[nodiscard]] std::vector<std::string> save_for(std::string_view tool, nlohmann::json const& input);

    // The origin of an HTTP(S) URL, with and without a path, or the URL itself
    // when it cannot be parsed safely. Used by `save_for` for `webfetch`.
    [[nodiscard]] std::vector<std::string> site(std::string_view url);

    // Evaluate without asking. `allows` is true only for a definite allow;
    // `assert_not_denied` fails only on a deny and never prompts.
    [[nodiscard]] bool    allows(policy const& subject, std::string_view action, std::string_view resource);
    [[nodiscard]] outcome assert_not_denied(policy const& subject, request const& req);

    // A TTY approval prompt. Returns `reject` when no terminal is available.
    [[nodiscard]] reply tty_ask(request const& req);

} // namespace dana::permission
