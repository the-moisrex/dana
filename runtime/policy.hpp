#pragma once

#include "agent.hpp"
#include "stage.hpp"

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
    // Built-ins allow the read-only inspection commands an agent needs constantly
    // (`git status`, `git diff`, `ls`, `rg`, `find`, …). A guarded built-in can
    // reject the flags that turn a read-only tool into a writer or an executor
    // (`find -exec`, `sort -o`, `git diff --output=…`), so the allow is narrow
    // without needing one rule per flag. `edit`/`write` are allowed when their
    // target path is inside the git root; everything else asks.
    //
    // A parent `.each` pre-approves its static `.exec` programs by passing them in
    // PROMPT_INNER_ALLOW; those grants are ordinary allow rules at source 0, so an
    // explicit deny still wins and a dynamic command (one the AI has not written
    // yet) still asks when it first exists.
    class engine {
      public:
        enum struct [[nodiscard]] action : unsigned char {
            allow,
            ask,
            deny,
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

        void set_yes(bool yes) {
            yes_ = yes;
        }

        [[nodiscard]] bool yes() const {
            return yes_;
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
            guard                    check;
        };

        void add(action verdict, std::string program, std::vector<std::string> args, int source, guard check = {});
        void load_file(std::filesystem::path const& path, int source);
        void parse_env(std::string_view name, action verdict, int source);

        bool                  yes_ = false;
        std::filesystem::path git_root_;
        std::filesystem::path working_dir_;
        std::vector<rule>     rules_;
    };

} // namespace dana::policy
