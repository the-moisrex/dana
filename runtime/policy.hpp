#pragma once

#include "agent.hpp"
#include "permission.hpp"
#include "stage.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dana::policy {

    // The command policy. Prompts are trusted code the user typed; the gate is for
    // *commands* (`.exec`, the `.exec` steps of a `.each` body, and the tool calls
    // an agent loop emits), because that is the only path from model output to
    // execution.
    //
    // Rules are tri-state (`allow`, `ask`, `deny`) and match a program plus its
    // arguments. The most specific rule wins; `deny` wins a specificity tie; a
    // higher-priority source wins a remaining tie:
    //
    //   PROMPT_POLICY_ALLOW/PROMPT_POLICY_DENY env (3)
    //   <git-root>/.prompt/policy                  (2)
    //   $XDG_CONFIG_HOME/prompt/policy             (1)
    //   built-ins                                  (0)
    //
    // Above all of those sits a compiled-in hard-restriction tier (sudo, su, dd,
    // mkfs*, shutdown, …). No user rule, higher source or specificity can
    // override it; `evaluate` reports it with `hard = true`.
    //
    // Built-ins allow the read-only inspection commands an agent needs constantly
    // (`git status`, `git diff`, `ls`, `rg`, `find`, …). A guarded built-in can
    // reject the flags that turn a read-only tool into a writer or an executor
    // (`find -exec`, `sort -o`, `git diff --output=…`), so the allow is narrow
    // without needing one rule per flag. `edit`/`write` are allowed when their
    // target path is inside the git root; everything else asks.
    //
    // A parent `.each` pre-approves its static `.exec` programs and passes them
    // through `chain_scope::grants`; `add_grants` turns them into ordinary allow
    // rules at source 0, so an explicit deny still wins and a dynamic command
    // (one the AI has not written yet) still asks when it first exists.
    class engine {
      public:
        enum struct [[nodiscard]] action : std::uint8_t {
            allow,
            ask,
            deny,
        };

        // Rule origins, ranked: a higher source wins a specificity tie. The
        // hard-restriction tier is separate and wins everything (see `evaluate`).
        static constexpr int source_builtin     = 0;
        static constexpr int source_inner       = 0; // parent .each grants via chain_scope
        static constexpr int source_user        = 1; // $XDG_CONFIG_HOME/prompt/policy
        static constexpr int source_project     = 2; // <git-root>/.prompt/policy
        static constexpr int source_environment = 3; // PROMPT_POLICY_ALLOW/DENY
        static constexpr int source_session     = 4; // interactive [a]lways/[d]eny

        // A decision plus the rule that produced it. `matched == false` means no
        // rule matched and the default (`ask`) applies.
        struct [[nodiscard]] decision {
            action                   verdict = action::ask;
            bool                     matched = false;
            bool                     hard    = false;
            std::string              program;
            std::vector<std::string> args;
            int                      source = source_builtin;
        };

        // A read-only snapshot of one effective rule, for `policy.list`.
        struct [[nodiscard]] rule_info {
            action                   verdict = action::ask;
            std::string              program;
            std::vector<std::string> args;
            int                      source = source_builtin;
            bool                     hard   = false;
        };

        explicit engine(environment const& env);

        // Throws soft_error when the command is denied or the user cancels. `label`
        // overrides the display line (a generated prompt chain shows all its
        // segments).
        void require(text::string_views argv, std::string_view label = {});
        void require_chain(text::string_views chain_tokens);

        // Approve a tool call by its own name and argv, not the `prompt <name> …`
        // wrapper. This is what makes `edit`/`write` path-scoped and lets `cli` be
        // checked as the command it will run. A user rule for the wrapper (`allow
        // cli`) still applies when the inner command asks.
        void require_tool(std::string_view name, text::string_views argv);

        [[nodiscard]] action decide(text::string_views argv) const;
        [[nodiscard]] action decide_tool(std::string_view name, text::string_views argv) const;

        // The same decisions with provenance (matched rule, source, hard flag).
        [[nodiscard]] decision evaluate(text::string_views argv) const;
        [[nodiscard]] decision evaluate_tool(std::string_view name, text::string_views argv) const;

        // Add an allow/deny rule for this connection/session. ACP uses it to
        // record a `session/request_permission` decision without writing the
        // user's on-disk policy.
        void add_session_rule(action verdict, std::string program, std::vector<std::string> args);

        // Every effective rule in evaluation order, for `policy.list`.
        [[nodiscard]] std::vector<rule_info> rules() const;

        // The user policy file this engine loaded (empty when no config dir).
        [[nodiscard]] std::filesystem::path const& user_policy() const {
            return user_policy_;
        }

        // Reset the user policy to empty. Writes a fresh 0600 file through a
        // symlink-safe temporary and renames it into place, so a symlinked
        // policy can never redirect the write. Returns false on failure.
        bool reset_user_policy();

        void set_yes(bool yes) {
            yes_ = yes;
        }

        [[nodiscard]] bool yes() const {
            return yes_;
        }

        // Pre-approved programs inherited from a parent `.each` (source_inner).
        void add_grants(std::span<std::string const> programs);

        // Transport approval callback. Empty means the TTY prompt fallback.
        void set_ask(permission::ask_fn ask) {
            ask_ = std::move(ask);
        }

      private:
        // A built-in predicate over the full argv. Returning false makes the rule
        // not match, so the next rule (usually the final `ask **`) decides.
        using guard = std::function<bool(text::string_views)>;

        struct rule {
            action                   verdict = action::ask;
            std::string              program;
            std::vector<std::string> args;
            int                      source      = 0;
            std::size_t              specificity = 0;
            bool                     hard        = false;
            guard                    check;
        };

        [[nodiscard]] static bool matches(rule const& candidate, text::string_views argv);

        void add(action                   verdict,
                 std::string              program,
                 std::vector<std::string> args,
                 int                      source,
                 guard                    check = {},
                 bool                     hard  = false);
        void load_file(std::filesystem::path const& path, int source);
        void parse_env(std::string_view name, action verdict, int source);

        bool                  yes_ = false;
        permission::ask_fn    ask_;
        std::filesystem::path git_root_;
        std::filesystem::path working_dir_;
        std::filesystem::path user_policy_;
        std::vector<rule>     rules_;
    };

    // Human-readable names for the list output and denial messages.
    [[nodiscard]] std::string_view action_name(engine::action verdict);
    [[nodiscard]] std::string_view source_name(int source);

} // namespace dana::policy
