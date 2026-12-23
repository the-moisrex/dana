#include "acp/agent.hpp"
#include "agents/naming.hpp"
#include "core/clipboard.hpp"
#include "core/env.hpp"
#include "core/environment.hpp"
#include "core/fs.hpp"
#include "core/git.hpp"
#include "core/lsp/broker.hpp"
#include "core/sanitize.hpp"
#include "core/strings.hpp"
#include "mcp/server.hpp"
#include "runtime/chain_runner.hpp"
#include "runtime/completion.hpp"
#include "runtime/line_completion.hpp"
#include "runtime/tool_registry.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <print>
#include <sstream>
#include <string>
#include <string_view>
#include <unistd.h>
#include <utility>
#include <vector>

// The prompts shell out to the repository's tools (bin/tse, jq, …) — there is
// no in-process interpreter here, so no ASan suppressions are needed.

// std::print/println may throw std::format_error or ios_base::failure; the
// format strings are literals and main has no recovery path.
// NOLINTNEXTLINE(bugprone-exception-escape)
int main(int argc, char** argv) {
    // The reusable LSP broker: a hidden mode that owns one language server and
    // answers `lsp.*` requests over a Unix socket. It must run before the
    // clipboard, stdin and chain machinery.
    if (argc > 1 && std::string_view(argv[1]) == "--lsp-broker") {
        return dana::lsp::run_broker(argc, argv);
    }

    // The MCP server: expose the callable prompt registry over stdio for an
    // editor/agent client. Like the LSP broker it must run before the clipboard,
    // stdin and chain machinery, because stdin/stdout are the protocol.
    if (argc > 1 && std::string_view(argv[1]) == "--mcp-server") {
        return dana::mcp::run_stdio_server(argc, argv);
    }

    // The ACP agent: expose sessions and prompt turns to an editor client over
    // stdio. Same early-exit rule as the MCP server: stdin/stdout are the
    // protocol.
    if (argc > 1 && std::string_view(argv[1]) == "--acp-agent") {
        return dana::acp::run_stdio_agent(argc, argv);
    }

    // `prompt --tui`: hand the terminal to the standalone TUI binary. Keeping it
    // a re-exec means `prompt` does not link any TUI code and the TUI stays a
    // separate, isolated target.
    if (argc > 1 && std::string_view(argv[1]) == "--tui") {
        if (auto const self = dana::fs::self_path()) {
            auto const candidate = self->parent_path() / "dana-tui";
            if (::access(candidate.c_str(), X_OK) == 0) {
                ::execv(candidate.c_str(), argv + 1);
            }
        }
        ::execvp("dana-tui", argv + 1);
        std::println(std::cerr, "prompt: could not exec dana-tui: {}", std::strerror(errno));
        return 127;
    }

    // `--no-prompt-files` turns `*.prompt` inlining off for this invocation. It
    // is a dispatcher flag, not a prompt argument: consume it here (the only
    // place it is honoured) so help, completion, chain parsing and history
    // never see it.
    bool expand_prompt_files_flag = true;
    if (argc > 1 && std::string_view(argv[1]) == "--no-prompt-files") {
        expand_prompt_files_flag = false;
        for (int i = 1; i + 1 < argc; ++i) {
            argv[i] = argv[i + 1];
        }
        --argc;
    }

    // The `.ai.*` / `.chat.*` prompt names are generated from the provider ×
    // agent cross-product. Register them before anything reads the catalog
    // (help, list, completion, chain parsing).
    dana::agents::register_agent_prompts();

    // Handle --help and --version early (only as first argument)
    if (argc > 1) {
        std::string_view const arg(argv[1]);
        if (arg == "--help" || arg == "-h") {
            // The dispatcher's usage text: it ships a fixed prompt set and
            // never scans for prompt files.
            std::print(std::cout, "{}", R"(Usage:
  prompt --help
  prompt list
  prompt list.tools
  prompt <name> [args...]                # run a single prompt
  prompt <name> [-- arg1 arg2 ...]       # explicit end of prompt flags

Shorthand (chain multiple prompts with args):
  prompt .note "Some details" .cli "pwd" .files app/prompt/main.cpp
  prompt .agents .git-dirty .commit

  Tokens starting with '.' or '-' that match a known prompt name are treated
  as prompt invocations. An unmatched '.'/'-' token in the head position is a
  hard error (exit 2), so a typo is never silently swallowed by the auto
  fallback; a path-like token containing '/' is still kept as an argument, and
  after a prompt has matched a '.foo' token is that prompt's argument. Bare
  words between them become that prompt's arguments. The first argument is
  also checked as a prompt name when no prompts have been matched yet.

Prompt files (the same shorthand, kept in a file):
  prompt debug.prompt
  prompt .note "context" debug.prompt .length short

  A token ending in .prompt that names a readable file is replaced, in place,
  by the tokens that file holds (the file is the chain after `prompt`, without
  the word `prompt` itself). Tokens are split on spaces and newlines; a `#` at
  the start of a token comments out the rest of its line; "..." and '...' quote
  (inside "..." only \" and \\ are escapes); nothing else is expanded (no $VAR,
  no globbing, no command substitution). A name is looked up next to the file
  that named it (the current directory at the top level), then
  <git-root>/.prompt/, then $XDG_CONFIG_HOME/prompt/prompts (default
  ~/.config/prompt/prompts). Files may include other files (8 levels deep,
  cycles rejected), a leading `prompt` token is ignored, and every token after
  `--` is copied verbatim. `prompt --no-prompt-files ...` as the first argument
  turns the pass off.

Functions (named, parameterized chains):
  prompt .func triage(task, ai=dseek) .note "{task}" .ai.{ai} .end .triage "tidy it"
  prompt .func hi .note hello .end .hi

  A `.func NAME(params) ... .end` block defines a function and `.name` calls it,
  exactly like a prompt. The signature is one token: `NAME` or
  `NAME(p, p=default)` (no spaces inside the parens). A call fills the declared
  params by position or with `--name value`/`--name=value`; in the body
  `{name}` is a value, `{@}` (as a whole token) the positionals past the
  declared ones, `{0}` the function name and `{N}` the Nth argument. A
  `{placeholder}` that is not a parameter is left alone for `.each`.
  Definitions live in the command, in a `.prompt` file, or in funcs files
  (<git-root>/.prompt/funcs, $XDG_CONFIG_HOME/prompt/funcs; project overrides
  user). A function may not shadow a built-in prompt or sink, and a bad
  definition is an error.

Examples:
  cat file.cpp | prompt cpp-debug
  prompt cpp-debug --flag value
  prompt .note "WIP: fixing parser bug" .files parser.h parser.cpp .cli "make test"
  prompt .agents .files one two three .note "Some details" .cli "pwd"
  prompt .note "review this" .files app/prompt/main.cpp .chat.dseek

Notes:
  - Ships a fixed set of built-in prompts; it never scans for prompt scripts.
  - Sinks (.chat.chatgpt/.chat.claude/.chat.dseek/.chat.gap/.chat.gemini/.chat.grok/.chat.kimi/.chat.perplexity)
    wait for the preceding chain, send its text to the site, and continue with
    the answer. The matching .ai.* sinks talk to the vendor's API instead. They
    share --with-context, --show-context, --on-error and --head.
  - .stash [NAME] saves the whole chain state (context, facts and flags) and
    .stashed [NAME...] restores it in a later invocation; .stash.list,
    .stash.show and .stash.drop manage the store.
  - 'prompt <name> --complete <prefix> [args...]' prints shell-completion
    candidates for the prompt (used by shell/completions.fish), one
    value<TAB>description per line, without running it.
  - 'prompt --complete-line <current> [args...]' answers for a whole command
    line: the dispatcher decides whether the token is a prompt name, the start
    of the next .name/-name step or an argument of the open prompt, and adds
    the *.prompt files it can inline. shell/completions.fish forwards here.
  - 'prompt list' lists available prompts with the first paragraph of each
    prompt's help as the description (--names for bare names only).
  - 'prompt list.tools' prints the full help text of every available prompt.
)");
            return 0;
        }
        if (arg == "--version" || arg == "-v") {
            std::println(std::cout, "prompt {}", PROMPT_VERSION);
            return 0;
        }
    }

    // Shell completion. Two forms, both answered here, before the clipboard is
    // initialized and before stdin is read: completion must not consume the
    // pipe, copy anything to the clipboard, or run the prompt.
    //
    //   prompt --complete-line <current> [prior args...]   a whole command line
    //   prompt <name> --complete <prefix> [prior args...]  one prompt's own
    //     (alias: `prompt --complete <name> [prefix] ...`)
    //
    // Both take their candidates from the same place: the prompt's own help for
    // its flags and its optional complete_fn for everything else.
    {
        auto const arg = [&](int i) {
            return std::string_view(argv[static_cast<std::size_t>(i)]);
        };

        // Whole-line mode: the shell forwards `commandline -ct` and the tokens
        // typed after `prompt`, and the dispatcher works out whether that token
        // is a prompt name, the start of the next `.`/`-` step, or an argument
        // of the open prompt — adding the `*.prompt` files it can inline.
        if (argc > 1 && arg(1) == "--complete-line") {
            std::string_view const        current = argc > 2 ? arg(2) : std::string_view{};
            std::vector<std::string_view> line;
            for (int i = 3; i < argc; ++i) {
                line.push_back(arg(i));
            }
            std::ostringstream out;
            dana::complete_line(current, line, dana::fs::find_git_root().value_or(std::filesystem::path{}), out);
            std::print(std::cout, "{}", out.str());
            return 0;
        }

        // The shell asks whether to add its own path candidates at this position
        // (it does not print anything): exit 0 means yes, 1 means no. AI prompts
        // take models as operands, so `-m`/`--system` values and bare positional
        // words never want paths.
        if (argc > 1 && arg(1) == "--complete-files") {
            std::string_view const        current = argc > 2 ? arg(2) : std::string_view{};
            std::vector<std::string_view> line;
            for (int i = 3; i < argc; ++i) {
                line.push_back(arg(i));
            }
            std::ostringstream sink;
            bool const         wants = dana::complete_line(
              current,
              line,
              dana::fs::find_git_root().value_or(std::filesystem::path{}),
              sink,
              false);
            return wants ? 0 : 1;
        }

        std::string_view              complete_name;
        std::string_view              prefix;
        std::vector<std::string_view> prior;
        bool                          wants_complete = false;
        if (argc > 1 && arg(1) == "--complete") {
            wants_complete = true;
            if (argc > 2) {
                complete_name = arg(2);
            }
            if (argc > 3) {
                prefix = arg(3);
            }
            for (int i = 4; i < argc; ++i) {
                prior.push_back(arg(i));
            }
        } else if (argc > 2) {
            for (int i = 2; i < argc; ++i) {
                if (arg(i) != "--complete") {
                    continue;
                }
                wants_complete = true;
                complete_name  = arg(1);
                if (i + 1 < argc) {
                    prefix = arg(i + 1);
                }
                for (int j = i + 2; j < argc; ++j) {
                    prior.push_back(arg(j));
                }
                break;
            }
        }
        if (wants_complete) {
            // Leading `.`/`-` prefixes are shorthands for the same prompt name.
            while (!complete_name.empty() && (complete_name.front() == '.' || complete_name.front() == '-')) {
                complete_name.remove_prefix(1);
            }
            if (auto const* desc = dana::find_tool(complete_name); desc != nullptr) {
                std::ostringstream out;
                dana::write_prompt_candidates(
                  *desc,
                  prefix,
                  prior,
                  out,
                  dana::fs::find_git_root().value_or(std::filesystem::path{}));
                std::print(std::cout, "{}", out.str());
            }
            return 0;
        }
    }
    std::string stdin_text;
    bool        has_stdin = false;
    if (isatty(STDIN_FILENO) == 0) {
        has_stdin = true;
        std::string line;
        while (std::getline(std::cin, line)) {
            stdin_text += line;
            stdin_text += '\n';
        }
    }

    dana::chain_request request;
    request.program             = argc > 0 && argv[0] != nullptr ? argv[0] : "prompt";
    request.expand_prompt_files = expand_prompt_files_flag;
    request.stdin_text          = std::move(stdin_text);
    request.has_stdin           = has_stdin;
    for (int i = 1; i < argc; ++i) {
        request.tokens.emplace_back(argv[i]);
    }
    return dana::run_chain(std::move(request)).exit_code;
}
