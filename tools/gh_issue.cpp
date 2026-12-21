#include "../core/process.hpp"
#include "../runtime/args.hpp"
#include "../runtime/tool_registry.hpp"
#include "core/strings.hpp"

#include <string>
#include <vector>

namespace dana {

    namespace {

        using dana::text::strip_trailing_newlines;

        // gh issue view <num> --json <field> -q <query> 2>/dev/null || true
        std::string
        gh_issue_field(std::string_view const number, std::string_view const field, std::string_view const query) {
            std::array<std::string_view, 6> storage = {
              "bash",
              "-c",
              R"(gh issue view "$0" --json "$1" -q "$2" 2>/dev/null)",
              number,
              field,
              query,
            };
            return strip_trailing_newlines(process::run_command(storage).stdout_data);
        }

    } // namespace

    static void execute_gh_issue_impl(basic_context& v) {
        // init_prompt --no-files: --head is validated (but unused -- this prompt
        // takes no files); everything else is treated as the issue number.
        head_lines_or_throw(v);
        auto rest = positional_args(v);

        std::string       issue_number = rest.empty() ? std::string{} : rest.front();
        std::string       issue_url;
        std::string       issue_title;
        std::string       issue_body;
        std::string       issue_labels;
        std::string       issue_comments;
        std::string const stdin_content = strip_trailing_newlines(v.input().text());
        std::string       error;

        if (!issue_number.empty()) {
            if (process::tool_exists("gh")) {
                issue_url      = gh_issue_field(issue_number, "url", ".url");
                issue_title    = gh_issue_field(issue_number, "title", ".title");
                issue_body     = gh_issue_field(issue_number, "body", ".body");
                issue_labels   = gh_issue_field(issue_number, "labels", "[.[].name]");
                issue_comments = gh_issue_field(
                  issue_number,
                  "comments",
                  R"raw(.comments | map("**\(.author.login)**: \(.body)") | join("\n\n"))raw");
            } else {
                error += "prompt gh.issue: Warning: 'gh' CLI is not installed. Falling back to stdin.\n";
                if (stdin_content.empty()) {
                    error += "prompt gh.issue: No issue data available. Pipe issue details or install gh CLI.\n";
                    throw soft_error{std::move(error)};
                }
            }
        }

        std::string output;
        output += R"PROMPT(Implement the following GitHub issue. Read the issue carefully, explore the
codebase to understand the current state, and produce a working implementation.
Follow existing code conventions, patterns, and project structure.

## Requirements

- Read relevant source files before writing any code.
- Make minimal, focused changes that solve the problem.
- Preserve existing code style and conventions.
- Do not add unnecessary abstractions or rewrites.
- Return your changes as a git diff that can be applied directly.

---

)PROMPT";

        if (!issue_title.empty()) {
            output += std::format("# Issue #{}: {}\n\n", issue_number, issue_title);
            if (!issue_url.empty()) {
                output += "URL: " + issue_url + "\n";
            }
            if (!issue_labels.empty()) {
                output += "Labels: " + issue_labels + "\n";
            }
            output += '\n';
            if (!issue_body.empty()) {
                output += issue_body + "\n";
            }
            if (!issue_comments.empty()) {
                output += "\n## Comments\n\n";
                output += issue_comments;
                output += '\n';
            }
            output += '\n';
        } else if (!stdin_content.empty()) {
            if (!issue_number.empty()) {
                output += std::format("# Issue #{} (provided via stdin)\n", issue_number);
            } else {
                output += "# Issue Description (provided via stdin)\n";
            }
            output += '\n';
            output += stdin_content + "\n";
            output += '\n';
        } else {
            error += "No issue data available.\n";
            throw soft_error{std::move(error), std::move(output)};
        }

        v.out()               = std::move(output);
        v.diagnostic_buffer() = error;
    }

    static node_task execute_gh_issue(basic_context& ctx) {
        execute_gh_issue_impl(ctx);
        co_return;
    }

    static void render_help_gh_issue(std::ostream& os) {
        os << R"EOF(Usage: prompt gh.issue <ISSUE_NUMBER>
       echo "issue context" | prompt gh.issue [ISSUE_NUMBER]

Fetch a GitHub issue and generate a prompt asking the AI to implement it.
Uses `gh issue view` to retrieve issue details. If `gh` is unavailable,
reads issue context from stdin or produces a generic implementation prompt.

Options:
  --head N   Keep only the first N lines of the embedded context
)EOF";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "gh.issue",
      .summary        = "Fetch a GitHub issue and generate a prompt asking the AI to implement it. Uses `gh issue "
                        "view` to retrieve issue details. If `gh` is unavailable, reads issue context from stdin "
                        "or produces a generic implementation prompt.",
      .render_help_fn = &render_help_gh_issue,
      .step_fn        = &execute_gh_issue,
      .category       = dana::tool_category::git,
    });

} // namespace dana
