#include "../runtime/project.hpp"

#include "../runtime/basic_context.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>

namespace dana {

    namespace {

        void publish_project(project::info const& p) {
            if (!p.languages.empty()) {
                context.published().set(fact_keys::project_language, project::to_string(p.languages.front()));
            }
            context.published().set(fact_keys::project_build, project::to_string(p.build));
            if (p.build_dir) {
                context.published().set(fact_keys::project_build_dir, p.build_dir->string());
            }
            context.published().set(fact_keys::project_package, project::to_string(p.package));
            context.published().set(fact_keys::project_tests, project::to_string(p.tests));
        }

        static node_task execute_project() {
            std::filesystem::path root = context.env().git_root;
            if (root.empty()) {
                root = std::filesystem::current_path();
            }

            for (auto const& arg : context.args()) {
                if (arg == "-h" || arg == "--help") {
                    co_yield std::string_view("Usage: prompt project [ROOT]");
                    co_return;
                }
                if (!arg.starts_with('-') && !arg.empty()) {
                    root = std::filesystem::path(std::string(arg));
                    break;
                }
            }

            project::info const info = project::detect(root, context.env());
            publish_project(info);

            co_yield project::summary_line(info);
            co_yield std::string_view("\n");

            if (!info.languages.empty()) {
                co_yield std::string_view("languages: ");
                for (std::size_t i = 0; i < info.languages.size(); ++i) {
                    if (i != 0) {
                        co_yield std::string_view(", ");
                    }
                    co_yield project::to_string(info.languages[i]);
                }
                co_yield std::string_view("\n");
            }
            if (info.build_dir) {
                co_yield "build dir: " + info.build_dir->string() + "\n";
            }
            if (info.tools.universal_ctags) {
                co_yield std::string_view("ctags: yes\n");
            }
            if (info.tools.compile_commands) {
                co_yield std::string_view("compile commands: yes\n");
            }
        }

        constexpr std::string_view help_project = R"HELP(Usage: prompt project [ROOT]

Detects the project shape at ROOT (the git root by default) and publishes it as
the `project.*` facts for later segments. Prints a compact summary.

Detected: languages (by tracked-file count), build system, package manager, test
framework, build directory and the presence of ctags/clangd tooling.

Options:
  -h, --help  Show this help
)HELP";
    } // namespace

    std::string project_title(tool_title_context const&) {
        return "Detect project";
    }

    DANA_TOOL({
      .name           = "project",
      .summary        = "Detects the project shape and publishes the `project.*` facts.",
      .render_help_fn = help_project | dana::as_help,
      .step_fn        = &execute_project,
      .title_fn       = &project_title,
      .category       = dana::tool_category::core,
    });

} // namespace dana
