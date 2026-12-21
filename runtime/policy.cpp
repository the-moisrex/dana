#include "policy.hpp"

#include "ask_bridge.hpp"
#include "core/strings.hpp"
#include "errors.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <print>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace dana::policy {

    namespace {

        constexpr std::size_t npos = std::string_view::npos;

        bool glob_match(std::string_view const pattern, std::string_view const text) noexcept try {
            std::size_t pattern_index = 0;
            std::size_t text_index    = 0;
            std::size_t star_index    = npos;
            std::size_t mark_index    = 0;
            while (text_index < text.size()) {
                if (pattern_index < pattern.size() &&
                    (pattern.at(pattern_index) == '?' || pattern.at(pattern_index) == text.at(text_index)))
                {
                    ++pattern_index;
                    ++text_index;
                } else if (pattern_index < pattern.size() && pattern.at(pattern_index) == '*') {
                    star_index = pattern_index++;
                    mark_index = text_index;
                } else if (star_index != npos) {
                    pattern_index = star_index + 1;
                    text_index    = ++mark_index;
                } else {
                    return false;
                }
            }
            while (pattern_index < pattern.size() && pattern.at(pattern_index) == '*') {
                ++pattern_index;
            }
            return pattern_index == pattern.size();
        } catch (...) {
            return false;
        }

        bool has_wildcard(std::string_view const value) noexcept {
            return value.find_first_of("*?") != npos;
        }

        bool program_matches(std::string_view const rule, std::string_view const program) noexcept try {
            if (rule == "*" || rule == "**") {
                return true;
            }
            std::string const base = agent::program_name(program);
            return glob_match(rule, program) || glob_match(rule, base);
        } catch (...) {
            return false;
        }

        // Rule arguments are a prefix of the command's arguments (`allow git status`
        // also permits `git status --short`); `**` is a final wildcard for the rest.
        bool args_match(text::string_views patterns, text::string_views argv) {
            if (patterns.empty()) {
                return true;
            }
            std::size_t index = 1; // argv[0] is the program
            for (std::size_t i = 0; i < patterns.size(); ++i) {
                if (patterns[i] == "**") {
                    return i + 1 == patterns.size();
                }
                if (index >= argv.size()) {
                    return false;
                }
                if (!glob_match(patterns[i], argv[index])) {
                    return false;
                }
                ++index;
            }
            return true;
        }

        // The "matched: …" line appended to a denial, naming the tier that won.
        std::string deny_detail(engine::decision const& d) {
            if (d.hard) {
                return "hard restriction (cannot be overridden)";
            }
            if (d.matched) {
                return std::string(source_name(d.source)) + " rule";
            }
            return {};
        }

        using dana::text::trim_view;

        std::vector<std::string> words_of(std::string_view line) {
            std::vector<std::string> words;
            std::size_t              i = 0;
            while (i < line.size()) {
                while (i < line.size() && std::isspace(static_cast<std::uint8_t>(line[i])) != 0) {
                    ++i;
                }
                std::size_t const begin = i;
                while (i < line.size() && std::isspace(static_cast<std::uint8_t>(line[i])) == 0) {
                    ++i;
                }
                if (i > begin) {
                    words.emplace_back(line.substr(begin, i - begin));
                }
            }
            return words;
        }

        // ---- built-in guards ---------------------------------------------------

        bool glob_any(std::string_view value, std::initializer_list<std::string_view> patterns) {
            return std::ranges::any_of(patterns, [value](std::string_view pattern) {
                return glob_match(pattern, value);
            });
        }

        bool
        any_arg_matches(text::string_views argv, std::size_t from, std::initializer_list<std::string_view> patterns) {
            for (std::size_t i = from; i < argv.size(); ++i) {
                if (glob_any(argv[i], patterns)) {
                    return true;
                }
            }
            return false;
        }

        // `true` when `raw` resolves inside `root`. Relative paths resolve against
        // `cwd`; symlinks are followed, so a link inside the repo that points out of
        // it is not treated as inside.
        bool path_inside(std::string_view raw, std::filesystem::path const& root, std::filesystem::path const& cwd) {
            if (root.empty() || raw.empty()) {
                return false;
            }
            std::error_code       ec;
            std::filesystem::path target{std::string(raw)};
            if (target.is_relative()) {
                target = cwd / target;
            }
            auto const resolved = std::filesystem::weakly_canonical(target, ec);
            if (ec) {
                return false;
            }
            auto const base = std::filesystem::weakly_canonical(root, ec);
            if (ec) {
                return false;
            }
            auto const relative = resolved.lexically_relative(base);
            if (relative.empty() || relative.is_absolute()) {
                return false;
            }
            auto const first = relative.begin();
            if (first == relative.end() || *first == "..") {
                return false;
            }
            // Repository metadata and the policy itself are not "current files":
            // writing `.git/hooks/*` or `.prompt/policy` would let a tool call
            // escalate its own permissions.
            for (auto const& component : relative) {
                if (component == ".git" || component == ".prompt") {
                    return false;
                }
            }
            return true;
        }

        // `find` can write (`-fprint*`, `-fls`) and execute (`-exec*`, `-ok*`).
        bool find_read_only(text::string_views argv) {
            return !any_arg_matches(
              argv,
              1,
              {
                "-delete",
                "-exec",
                "-exec*",
                "-ok",
                "-ok*",
                "-fprint*",
                "-fls*",
                "-fprintf*",
              });
        }

        // `tree -o FILE` writes its output to a file.
        bool tree_read_only(text::string_views argv) {
            return !any_arg_matches(argv, 1, {"-o", "-o*", "--output", "--output=*"});
        }

        // `sort -o FILE` writes; `--compress-program` executes a program.
        bool sort_read_only(text::string_views argv) {
            return !any_arg_matches(
              argv,
              1,
              {
                "-o",
                "-o*",
                "--output",
                "--output=*",
                "--compress-program",
                "--compress-program=*",
              });
        }

        // `date -s`/`--set` changes the system clock.
        bool date_read_only(text::string_views argv) {
            return !any_arg_matches(argv, 1, {"-s", "-s*", "--set", "--set=*"});
        }

        // `rg --pre` runs a command per file; `-z`/`--search-zip` may spawn a
        // decompressor. A combined short flag (`-nz`) is rejected too.
        bool rg_read_only(text::string_views argv) {
            if (any_arg_matches(
                  argv,
                  1,
                  {
                    "--pre",
                    "--pre=*",
                    "--pre-glob",
                    "--pre-glob=*",
                    "--search-zip",
                    "--search-zip=*",
                  }))
            {
                return false;
            }
            for (std::size_t i = 1; i < argv.size(); ++i) {
                std::string_view const arg = argv[i];
                if (arg.size() >= 2 && arg.front() == '-' && arg[1] != '-' && arg.contains('z')) {
                    return false;
                }
            }
            return true;
        }

        // Global git options that do not run a program or change the repository.
        bool git_global_safe(std::string_view arg) {
            return arg == "--no-pager" || arg == "-P" || arg == "--no-optional-locks" || arg == "--literal-pathspecs" ||
                   arg == "--no-replace-objects" || arg == "--no-advice";
        }

        // `git branch`/`git tag` list by default, but a positional creates one and
        // several flags mutate. Only listing flags are accepted; a positional is
        // allowed only after `--list`/`-l` (a pattern) or as the value of a
        // listing-only flag such as `--contains`.
        bool git_listing(text::string_views argv, std::size_t index, bool tag) {
            bool list = false;
            for (; index < argv.size(); ++index) {
                std::string_view const arg = argv[index];
                if (arg == "--") {
                    for (++index; index < argv.size(); ++index) {
                        if (!list) {
                            return false;
                        }
                    }
                    return true;
                }
                if (arg == "-l" || arg == "--list") {
                    list = true;
                    continue;
                }
                if (!arg.empty() && arg.front() == '-') {
                    if (tag) {
                        if (glob_any(
                              arg,
                              {
                                "-d",
                                "--delete",
                                "-a",
                                "--annotate",
                                "-s",
                                "--sign",
                                "-u",
                                "--local-user",
                                "-m",
                                "--message",
                                "-F",
                                "--file",
                                "-f",
                                "--force",
                                "-e",
                                "--edit",
                                "--create-reflog",
                                "--help",
                                "--web",
                              }))
                        {
                            return false;
                        }
                    } else {
                        if (glob_any(
                              arg,
                              {
                                "-d",
                                "-D",
                                "--delete",
                                "-m",
                                "-M",
                                "--move",
                                "-c",
                                "-C",
                                "--copy",
                                "-f",
                                "--force",
                                "-u",
                                "--set-upstream-to",
                                "--unset-upstream",
                                "--edit-description",
                                "-t",
                                "--track",
                                "--create-reflog",
                                "--no-create-reflog",
                                "--help",
                                "--web",
                              }))
                        {
                            return false;
                        }
                    }
                    if (arg == "--contains" || arg == "--merged" || arg == "--no-merged" || arg == "--points-at" ||
                        arg == "--sort" || arg == "--format")
                    {
                        ++index; // consume the value
                        continue;
                    }
                    if (tag) {
                        if (glob_any(
                              arg,
                              {
                                "-n",
                                "-n*",
                                "--contains=*",
                                "--merged=*",
                                "--no-merged=*",
                                "--points-at=*",
                                "--sort=*",
                                "--format=*",
                                "--column*",
                                "--no-column",
                                "--color*",
                                "--no-color",
                                "-i",
                                "--ignore-case",
                                "--omit-empty",
                              }))
                        {
                            continue;
                        }
                    } else {
                        if (glob_any(
                              arg,
                              {
                                "-a",
                                "--all",
                                "-r",
                                "--remotes",
                                "-v",
                                "-v*",
                                "--verbose",
                                "--show-current",
                                "--no-color",
                                "--color",
                                "--color=*",
                                "--column",
                                "--column=*",
                                "--no-column",
                                "--sort=*",
                                "--format=*",
                                "--contains=*",
                                "--merged=*",
                                "--no-merged=*",
                                "--points-at=*",
                                "--ignore-case",
                                "-i",
                                "--no-abbrev",
                                "--abbrev=*",
                              }))
                        {
                            continue;
                        }
                    }
                    return false;
                }
                if (!list) {
                    return false;
                }
            }
            return true;
        }

        // `git config <key>` reads; `<key> <value>` writes. A `--get*`/`--list`
        // flag makes the intent explicit; the mutating flags are refused.
        bool git_config_read_only(text::string_views argv, std::size_t index) {
            bool        get         = false;
            std::size_t positionals = 0;
            for (; index < argv.size(); ++index) {
                std::string_view const arg = argv[index];
                if (arg == "--get" || arg == "--get-all" || arg == "--get-regexp" || arg == "--get-urlmatch" ||
                    arg == "--list" || arg == "-l")
                {
                    get = true;
                    continue;
                }
                if (arg.starts_with("--get=")) {
                    get = true;
                    continue;
                }
                if (glob_any(
                      arg,
                      {
                        "--unset",
                        "--unset-all",
                        "--add",
                        "--replace-all",
                        "--rename-section",
                        "--remove-section",
                        "--edit",
                        "-e",
                        "--help",
                        "--web",
                      }))
                {
                    return false;
                }
                if (!arg.empty() && arg.front() == '-') {
                    continue;
                }
                ++positionals;
            }
            return get || positionals <= 1;
        }

        // The read-only git surface an agent uses: inspect the tree, history,
        // branches, tags, the stash and the configuration. Anything that writes,
        // fetches, runs a hook or opens a pager asks.
        bool git_read_only(text::string_views argv) {
            std::size_t index = 1;
            while (index < argv.size() && git_global_safe(argv[index])) {
                ++index;
            }
            if (index >= argv.size()) {
                return false;
            }
            std::string_view const sub = argv[index];
            ++index;
            if (sub.empty() || sub.front() == '-') {
                return false;
            }
            if (sub == "status") {
                return !any_arg_matches(argv, index, {"--help", "--web"});
            }
            if (sub == "diff" || sub == "log" || sub == "show") {
                return !any_arg_matches(
                  argv,
                  index,
                  {
                    "--output",
                    "--output=*",
                    "--ext-diff",
                    "--textconv",
                    "--show-signature",
                    "--format=*%G*",
                    "--pretty=*%G*",
                    "--help",
                    "--web",
                  });
            }
            if (sub == "grep") {
                return !any_arg_matches(argv, index, {"--open-files-in-pager", "-O", "-O*", "--help", "--web"});
            }
            if (sub == "blame") {
                return !any_arg_matches(argv, index, {"--textconv", "--output", "--output=*", "--help", "--web"});
            }
            if (sub == "branch" || sub == "tag") {
                return git_listing(argv, index, sub == "tag");
            }
            if (sub == "stash") {
                if (index >= argv.size()) {
                    return false;
                }
                std::string_view const op = argv[index];
                return (op == "list" || op == "show") && !any_arg_matches(argv, index + 1, {"--help", "--web"});
            }
            if (sub == "worktree") {
                return index < argv.size() && argv[index] == "list" &&
                       !any_arg_matches(argv, index + 1, {"--help", "--web"});
            }
            if (sub == "remote") {
                if (index >= argv.size()) {
                    return true;
                }
                std::string_view const op = argv[index];
                return (op == "-v" || op == "--verbose" || op == "show" || op == "get-url") &&
                       !any_arg_matches(argv, index + 1, {"--help", "--web"});
            }
            if (sub == "config") {
                return git_config_read_only(argv, index);
            }
            if (sub == "reflog") {
                if (index >= argv.size()) {
                    return true;
                }
                std::string_view const op = argv[index];
                return (op == "show" || op == "list" || op == "exists") &&
                       !any_arg_matches(argv, index + 1, {"--help", "--web"});
            }
            if (sub == "rev-parse" || sub == "rev-list" || sub == "ls-files" || sub == "ls-tree" || sub == "cat-file" ||
                sub == "shortlog" || sub == "describe" || sub == "merge-base" || sub == "show-ref" ||
                sub == "for-each-ref" || sub == "name-rev")
            {
                return !any_arg_matches(argv, index, {"--help", "--web"});
            }
            return false;
        }

        // A `cli` token is safe to unwrap only when bash's `eval` would reproduce
        // it exactly: no whitespace, quotes, globs, expansions or compound syntax.
        bool shell_simple(std::string_view token) {
            if (token.empty()) {
                return false;
            }
            return std::ranges::none_of(token, [](char const c) {
                return std::isspace(static_cast<std::uint8_t>(c)) != 0 || c == ';' || c == '|' || c == '&' ||
                       c == '$' || c == '`' || c == '<' || c == '>' || c == '(' || c == ')' || c == '{' || c == '}' ||
                       c == '*' || c == '?' || c == '[' || c == ']' || c == '~' || c == '\'' || c == '"' || c == '\\' ||
                       c == '!' || c == '#';
            });
        }

        // A built-in allow is for the real tool, not a relative script that happens
        // to share its name: `git` and `/usr/bin/git` are fine, `./git` is not.
        bool trusted_program(std::string_view program) {
            return program.find_last_of('/') == npos || program.front() == '/';
        }

        [[noreturn]] void deny_command(std::string_view display, std::string_view detail = {}) {
            std::string message = "prompt: command denied by policy: " + std::string(display) + "\n";
            if (!detail.empty()) {
                message += "  matched: ";
                message += detail;
                message += "\n";
            }
            message += "(edit ~/.config/prompt/policy or .prompt/policy to change this)\n";
            throw soft_error{std::move(message)};
        }

        // The command `cli` will run, with its `--head` flag removed. Returns false
        // when the call is not a plain command (so the wrapper itself is checked).
        bool cli_command(text::string_views argv, std::vector<std::string>& out) {
            std::size_t index = 0;
            while (index < argv.size()) {
                std::string_view const arg = argv[index];
                if (arg == "--head") {
                    index += 2;
                    continue;
                }
                if (arg.starts_with("--head=")) {
                    ++index;
                    continue;
                }
                break;
            }
            if (index >= argv.size()) {
                return false;
            }
            for (std::size_t i = index; i < argv.size(); ++i) {
                if (!shell_simple(argv[i])) {
                    return false;
                }
                out.emplace_back(argv[i]);
            }
            return !out.empty();
        }

    } // namespace

    engine::engine(environment const& env) : git_root_(env.git_root), working_dir_(env.working_dir) {
        // Wrap every built-in allow so a relative path (`./git`) cannot borrow it.
        auto const builtin = [](std::function<bool(text::string_views)> inner = {}) {
            return [inner = std::move(inner)](text::string_views argv) {
                if (argv.empty() || !trusted_program(argv[0])) {
                    return false;
                }
                return !inner || inner(argv);
            };
        };

        // TSE tools are read-only data fetchers; md.extract only reads its input.
        for (
          auto const* program :
          {"tse", "tse.intraday", "tse.codal", "tse.find", "tse.resolve", "tse.snapshot", "tse.schema", "md.extract"})
        {
            add(action::allow, program, {}, 0, builtin());
        }

        // Read-only inspection commands. These only read the workspace; the ones
        // with a write/exec flag get a guard below.
        for (auto const* program :
             {
               "ls",       "pwd",     "cat",      "head",     "tail",     "wc",      "stat",      "file", "du",
               "df",       "grep",    "which",    "type",     "uname",    "id",      "whoami",    "echo", "printf",
               "tr",       "diff",    "cmp",      "comm",     "jq",       "true",    "false",     "test", "[",
               "basename", "dirname", "realpath", "readlink", "md5sum",   "sha1sum", "sha256sum", "od",   "hexdump",
               "nl",       "column",  "fold",     "fmt",      "rev",      "tac",     "paste",     "join", "expand",
               "unexpand", "numfmt",  "expr",     "seq",      "printenv",
             })
        {
            add(action::allow, program, {}, 0, builtin());
        }

        add(action::allow, "find", {}, 0, builtin(&find_read_only));
        add(action::allow, "tree", {}, 0, builtin(&tree_read_only));
        add(action::allow, "sort", {}, 0, builtin(&sort_read_only));
        add(action::allow, "date", {}, 0, builtin(&date_read_only));
        add(action::allow, "rg", {}, 0, builtin(&rg_read_only));
        add(action::allow, "git", {}, 0, builtin(&git_read_only));

        // The read-only tool names the agent loop exposes directly. These are
        // policy *decisions*, not an authorization bypass: a user rule with a
        // higher source can still deny them. `grep` is already covered above by
        // its program rule.
        for (auto const* tool : {"read", "glob", "files"}) {
            add(action::allow, tool, {}, 0, builtin());
        }

        // Editing a file in the current repository is the agent's normal work. The
        // target is the last operand (`schema::parse` emits flags before operands),
        // and a path outside the git root still asks.
        auto const in_repo = [root = git_root_, cwd = working_dir_](text::string_views argv) {
            return argv.size() >= 2 && path_inside(argv.back(), root, cwd);
        };
        add(action::allow, "edit", {}, 0, in_repo);
        add(action::allow, "write", {}, 0, in_repo);
        // `nolint` edits a file too; its target is the last operand, like edit/write.
        add(action::allow, "nolint", {}, 0, in_repo);

        for (auto const* program : {"sudo", "su", "dd", "mkfs*", "shutdown", "reboot", "poweroff", "halt"}) {
            // Hard restrictions: compiled in and above every user source. A user
            // `allow sudo` (or a higher-source env allow) cannot override these.
            add(action::deny, program, {}, 0, {}, true);
        }
        add(action::ask, "**", {}, 0);

        if (char const* xdg = std::getenv("XDG_CONFIG_HOME"); xdg != nullptr && *xdg != '\0') {
            user_policy_ = std::filesystem::path(xdg) / "prompt" / "policy";
        } else if (char const* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
            user_policy_ = std::filesystem::path(home) / ".config" / "prompt" / "policy";
        }
        if (!user_policy_.empty()) {
            load_file(user_policy_, source_user);
        }
        if (!env.git_root.empty()) {
            load_file(env.git_root / ".prompt" / "policy", source_project);
        }

        parse_env("PROMPT_POLICY_ALLOW", action::allow, source_environment);
        parse_env("PROMPT_POLICY_DENY", action::deny, source_environment);
        // Grants passed by a parent `.each`: static programs it approved once.
        parse_env("PROMPT_INNER_ALLOW", action::allow, source_inner);
    }

    void engine::add(
      action                   verdict,
      std::string              program,
      std::vector<std::string> args,
      int                      source,
      guard                    check,
      bool                     hard) {
        std::size_t specificity = 0;
        if (!program.empty() && !has_wildcard(program)) {
            ++specificity;
        }
        for (auto const& arg : args) {
            if (arg != "*" && arg != "**" && !has_wildcard(arg)) {
                ++specificity;
            }
        }
        rules_.push_back(rule{
          .verdict     = verdict,
          .program     = std::move(program),
          .args        = std::move(args),
          .source      = source,
          .specificity = specificity,
          .hard        = hard,
          .check       = std::move(check),
        });
    }

    bool engine::matches(rule const& candidate, text::string_views argv) {
        if (argv.empty() || !program_matches(candidate.program, argv[0])) {
            return false;
        }
        if (!args_match(candidate.args, argv)) {
            return false;
        }
        return !candidate.check || candidate.check(argv);
    }

    void engine::load_file(std::filesystem::path const& path, int source) {
        std::ifstream file(path);
        if (!file) {
            return;
        }
        std::string line;
        std::size_t number = 0;
        while (std::getline(file, line)) {
            ++number;
            auto const text = trim_view(line);
            if (text.empty() || text.front() == '#') {
                continue;
            }
            auto words = words_of(text);
            if (words.size() < 2) {
                std::println(stderr,
                             "prompt: policy {}:{}: expected 'allow|ask|deny PROGRAM [ARGS...]'",
                             path.c_str(),
                             number);
                continue;
            }
            action verdict = action::ask;
            if (words[0] == "allow") {
                verdict = action::allow;
            } else if (words[0] == "deny") {
                verdict = action::deny;
            } else if (words[0] == "ask") {
                verdict = action::ask;
            } else {
                std::println(stderr, "prompt: policy {}:{}: unknown action '{}'", path.c_str(), number, words[0]);
                continue;
            }
            std::vector<std::string> args(words.begin() + 2, words.end());
            add(verdict, words[1], std::move(args), source);
        }
    }

    void engine::parse_env(std::string_view name, action verdict, int source) {
        char const* value = std::getenv(std::string(name).c_str());
        if (value == nullptr) {
            return;
        }
        std::string_view text(value);
        while (!text.empty()) {
            auto const       comma = text.find(',');
            std::string_view part  = text.substr(0, comma);
            text                   = comma == npos ? std::string_view{} : text.substr(comma + 1);
            part                   = trim_view(part);
            if (!part.empty()) {
                add(verdict, std::string(part), {}, source);
            }
        }
    }

    engine::decision engine::evaluate(text::string_views argv) const {
        if (argv.empty()) {
            return {};
        }
        // The hard-restriction tier is checked first and wins everything: no
        // user allow, higher source, or specificity can override it.
        for (auto const& candidate : rules_) {
            if (candidate.hard && matches(candidate, argv)) {
                return decision{
                  .verdict = action::deny,
                  .matched = true,
                  .hard    = true,
                  .program = candidate.program,
                  .args    = candidate.args,
                  .source  = candidate.source,
                };
            }
        }
        rule const* best = nullptr;
        for (auto const& candidate : rules_) {
            if (candidate.hard || !matches(candidate, argv)) {
                continue;
            }
            if (best == nullptr) {
                best = &candidate;
                continue;
            }
            bool better = false;
            if (candidate.specificity != best->specificity) {
                better = candidate.specificity > best->specificity;
            } else if (candidate.source != best->source) {
                better = candidate.source > best->source;
            } else if (candidate.verdict != best->verdict) {
                // deny wins a full tie; then allow; then ask.
                better = candidate.verdict == action::deny ||
                         (candidate.verdict == action::allow && best->verdict == action::ask);
            }
            if (better) {
                best = &candidate;
            }
        }
        if (best == nullptr) {
            return {};
        }
        return decision{
          .verdict = best->verdict,
          .matched = true,
          .hard    = best->hard,
          .program = best->program,
          .args    = best->args,
          .source  = best->source,
        };
    }

    engine::action engine::decide(text::string_views argv) const {
        return evaluate(argv).verdict;
    }

    engine::decision engine::evaluate_tool(std::string_view name, text::string_views argv) const {
        std::vector<std::string> inner;
        if (name == "cli" && cli_command(argv, inner)) {
            decision inner_decision = evaluate(inner);
            if (inner_decision.verdict != action::ask) {
                return inner_decision;
            }
            std::vector<std::string> wrapper{std::string(name)};
            wrapper.insert(wrapper.end(), argv.begin(), argv.end());
            return evaluate(wrapper);
        }
        std::vector<std::string> chain{std::string(name)};
        chain.insert(chain.end(), argv.begin(), argv.end());
        return evaluate(chain);
    }

    engine::action engine::decide_tool(std::string_view name, text::string_views argv) const {
        return evaluate_tool(name, argv).verdict;
    }

    void engine::add_session_rule(action verdict, std::string program, std::vector<std::string> args) {
        add(verdict, std::move(program), std::move(args), source_session);
    }

    std::vector<engine::rule_info> engine::rules() const {
        std::vector<rule_info> out;
        out.reserve(rules_.size());
        for (auto const& entry : rules_) {
            out.push_back(rule_info{
              .verdict = entry.verdict,
              .program = entry.program,
              .args    = entry.args,
              .source  = entry.source,
              .hard    = entry.hard,
            });
        }
        return out;
    }

    bool engine::reset_user_policy() {
        if (user_policy_.empty()) {
            return false;
        }
        std::error_code error;
        std::filesystem::create_directories(user_policy_.parent_path(), error);
        if (error) {
            return false;
        }
        // Write a fresh empty policy through a unique temporary opened with
        // O_NOFOLLOW, then rename it over the target. `rename` replaces the
        // directory entry (even a symlink) atomically and never writes through
        // it, so a symlinked policy cannot redirect the reset.
        std::filesystem::path const temporary   = user_policy_.string() + ".tmp." + std::to_string(::getpid());
        constexpr int               policy_mode = 0600;
        int const                   descriptor =
          ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, policy_mode);
        if (descriptor < 0) {
            return false;
        }
        ::fchmod(descriptor, policy_mode);
        ::fsync(descriptor);
        ::close(descriptor);
        std::filesystem::rename(temporary, user_policy_, error);
        if (error) {
            ::unlink(temporary.c_str());
            return false;
        }
        return true;
    }

    std::string_view action_name(engine::action verdict) {
        switch (verdict) {
            case engine::action::allow: return "allow";
            case engine::action::ask: return "ask";
            case engine::action::deny: return "deny";
        }
        return "ask";
    }

    std::string_view source_name(int source) {
        switch (source) {
            case engine::source_builtin: return "builtin";
            case engine::source_user: return "user";
            case engine::source_project: return "project";
            case engine::source_environment: return "environment";
            case engine::source_session: return "session";
            default: return "unknown";
        }
    }

    void engine::require(text::string_views argv, std::string_view label) {
        if (argv.empty()) {
            throw usage_error{"prompt: empty command\n"};
        }
        std::string const display = label.empty() ? agent::join_argv(argv) : std::string(label);

        decision const verdict = evaluate(argv);
        if (verdict.verdict == action::allow) {
            return;
        }
        if (verdict.verdict == action::deny) {
            deny_command(display, deny_detail(verdict));
        }
        if (yes_ || std::getenv("PROMPT_INNER_YES") != nullptr || std::getenv("DANA_YES") != nullptr) {
            return;
        }

        // A chain child talks to the editor through its parent instead of the
        // terminal the TUI owns.
        if (ask_bridge::available()) {
            permission::request req;
            req.action        = "shell";
            req.resources     = {display};
            req.save          = {agent::program_name(argv[0])};
            req.message       = "run this command?\n  " + display;
            auto const answer = ask_bridge::ask_permission(req);
            if (answer.kind == permission::reply_kind::once) {
                return;
            }
            if (answer.kind == permission::reply_kind::always) {
                add(action::allow, agent::program_name(argv[0]), {}, source_session);
                return;
            }
            throw soft_error{"prompt: command cancelled: " + display + "\n"};
        }

        std::FILE* tty = std::fopen("/dev/tty", "r+");
        if (tty == nullptr) {
            throw soft_error{"prompt: command needs approval but no terminal is available: " + display +
                             "\n(add an `allow` rule to ~/.config/prompt/policy, or pass --yes)\n"};
        }
        std::fprintf(tty, "prompt: run this command?\n  %s\n[y]es / [n]o / [a]lways / [d]eny > ", display.c_str());
        std::fflush(tty);
        std::array<char, 64> line{};
        bool const           read = std::fgets(line.data(), static_cast<int>(line.size()), tty) != nullptr;
        std::fclose(tty);
        if (!read) {
            throw soft_error{"prompt: command cancelled: " + display + "\n"};
        }

        char const answer = static_cast<char>(std::tolower(static_cast<std::uint8_t>(line[0])));
        if (answer == 'y') {
            return;
        }
        if (answer == 'a') {
            add(action::allow, agent::program_name(argv[0]), {}, source_session);
            return;
        }
        if (answer == 'd') {
            add(action::deny, agent::program_name(argv[0]), {}, source_session);
            throw soft_error{"prompt: command denied for this session: " + display + "\n"};
        }
        throw soft_error{"prompt: command cancelled: " + display + "\n"};
    }

    void engine::require_chain(text::string_views chain_tokens) {
        std::vector<std::string> argv;
        argv.reserve(chain_tokens.size() + 1);
        argv.emplace_back("prompt");
        for (auto const& token : chain_tokens) {
            argv.emplace_back(token);
        }
        require(argv, agent::join_argv(argv));
    }

    void engine::require_tool(std::string_view name, text::string_views argv) {
        std::vector<std::string> inner;
        if (name == "cli" && cli_command(argv, inner)) {
            decision const inner_decision = evaluate(inner);
            if (inner_decision.verdict == action::deny) {
                deny_command(agent::join_argv(inner), deny_detail(inner_decision));
            }
            if (inner_decision.verdict == action::allow) {
                return;
            }
            std::vector<std::string> wrapper{std::string(name)};
            wrapper.insert(wrapper.end(), argv.begin(), argv.end());
            decision const wrapper_decision = evaluate(wrapper);
            if (wrapper_decision.verdict == action::deny) {
                deny_command(agent::join_argv(wrapper), deny_detail(wrapper_decision));
            }
            if (wrapper_decision.verdict == action::allow) {
                return;
            }
            // The inner command is the more useful thing to show at the prompt.
            require(inner, agent::join_argv(inner));
            return;
        }

        std::vector<std::string> chain{std::string(name)};
        chain.insert(chain.end(), argv.begin(), argv.end());
        require(chain, agent::join_argv(chain));
    }

} // namespace dana::policy
