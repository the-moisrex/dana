#include "../core/fs.hpp"
#include "../core/git.hpp"
#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/file_scope.hpp"
#include "../runtime/tool_registry.hpp"

#include <span>
#include <string>
#include <vector>

namespace dana {

    namespace {

        // git -C <root> ls-files -- <patterns...>: tracked files under the root.
        std::vector<std::string> git_ls_files(basic_context const& v, text::string_views patterns) {
            std::vector<std::string> const pathspec(patterns.begin(), patterns.end());
            try {
                return git::tracked_files(v.env().git_root.string(), pathspec);
            } catch (...) {
                return {};
            }
        }

        bool contains_ci_path(std::string_view line) {
            static std::string const needle = ".github/workflows/";
            std::string              lower;
            lower.reserve(line.size());
            for (char c : line) {
                lower += static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
            }
            return lower.contains(needle);
        }

    } // namespace

    static void execute_ci_impl(basic_context& v) {
        auto opts = file_options_or_throw(v);

        std::string output;
        output +=
          "You are a CI/CD pipeline expert.\nReview the provided pipeline configurations for correctness, security, "
          "and "
          "efficiency.\n\nFocus on:\n- Security: secrets handling, GITHUB_TOKEN scope, artifact permissions\n- "
          "Reliability: flaky test handling, retry logic, timeout configuration\n- Speed: parallel jobs, caching "
          "strategies, dependency optimization\n- Maintainability: reusable workflows, matrix builds, clear job "
          "naming\n- Best practices: pinned action versions, branch protection, status checks\n- Cost: unused jobs, "
          "excessive runner minutes, artifact retention\n\nProvide specific improvements as a git diff.\n\n";

        std::vector<std::string> ci_files;
        if (!v.env().git_root.empty()) {
            auto const append = [&](auto const& lines) {
                for (auto const& line : lines) {
                    ci_files.push_back(v.env().git_root.string() + "/" + line);
                }
            };
            for (auto const& f : git_ls_files(v, {"*.yml", "*.yaml"})) {
                if (contains_ci_path(f)) {
                    ci_files.push_back(v.env().git_root.string() + "/" + f);
                }
            }
            append(git_ls_files(
              v,
              {
                ".gitlab-ci.yml",
                ".gitlab-ci.yaml",
                "**/.gitlab-ci.yml",
                "**/.gitlab-ci.yaml",
              }));
            append(git_ls_files(v, {"*Jenkinsfile*"}));
            append(git_ls_files(v, {"*Dockerfile*", "*dockerfile*", "*docker-compose*", "*compose.y*"}));
            append(git_ls_files(v, {".circleci/config.yml", "**/.circleci/config.yml"}));
            append(git_ls_files(v, {".travis.yml", "**/.travis.yml"}));
        }

        if (ci_files.empty()) {
            output  += R"PROMPT(No CI/CD configuration files found in this repository.
Searched for: GitHub Actions, GitLab CI, Jenkins, Docker, CircleCI, Travis CI.
)PROMPT";
            v.out()  = std::move(output);
            return;
        }

        std::vector<std::string> seen;
        file_scope               scope(v.prior());
        for (auto const& file : ci_files) {
            bool dup = false;
            for (auto const& s : seen) {
                if (s == file) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                continue;
            }
            seen.push_back(file);

            std::error_code ec;
            if (std::filesystem::is_regular_file(file, ec)) {
                if (opts.dedup && scope.seen(file)) {
                    continue;
                }
                std::filesystem::path p(file);
                auto                  label =
                  fs::relative_path(p, v.env().git_root.empty() ? std::nullopt : std::optional(v.env().git_root));
                scope.mark(p);
                std::string const header = std::format("File: {}\n\n", label.string());
                std::string const body   = fenced_file_body(
                  infer_lang(p),
                  number_lines(trim_context_nl(read_file(p), opts.head_lines), opts.numbered),
                  true);
                output += render_file_block(label.string(), header, body, {}, v.api_mode());
            }
        }

        v.out() = std::move(output);
        v.published().set(fact_keys::files, scope.fact());
    }

    static node_task execute_ci(basic_context& ctx) {
        execute_ci_impl(ctx);
        co_return;
    }

    static void render_help_ci(std::ostream& os) {
        os << file_usage_help("ci", "", "echo \"task description\"") << R"EOF(
CI/CD pipeline review prompt.
Automatically finds and embeds all CI/CD configuration files from the repository
(GitHub Actions, GitLab CI, Jenkins, Docker, etc.).

Options:
)EOF" << file_options_help("each embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "ci",
      .summary        = "CI/CD pipeline review prompt. Automatically finds and embeds all CI/CD configuration "
                        "files from the repository (GitHub Actions, GitLab CI, Jenkins, Docker, etc.).",
      .render_help_fn = &render_help_ci,
      .step_fn        = &execute_ci,
      .files          = file_effect::embeds,
      .category       = dana::tool_category::code,
    });

} // namespace dana
