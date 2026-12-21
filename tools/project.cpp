#include "../runtime/project.hpp"

#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>

namespace dana {

    namespace {

        void publish_project(project::info const& p, basic_context& r) {
            if (!p.languages.empty()) {
                r.published().set(fact_keys::project_language, project::to_string(p.languages.front()));
            }
            r.published().set(fact_keys::project_build, project::to_string(p.build));
            if (p.build_dir) {
                r.published().set(fact_keys::project_build_dir, p.build_dir->string());
            }
            r.published().set(fact_keys::project_package, project::to_string(p.package));
            r.published().set(fact_keys::project_tests, project::to_string(p.tests));
        }

    } // namespace

    static node_task execute_project(basic_context& v) {
        std::filesystem::path root = v.env().git_root;
        if (root.empty()) {
            root = std::filesystem::current_path();
        }

        for (auto const& arg : v.args()) {
            if (arg == "-h" || arg == "--help") {
                {
                    std::string const dana_yield_chunk("Usage: prompt project [ROOT]");
                    co_yield std::string_view(dana_yield_chunk);
                }
                co_return;
            }
            if (!arg.starts_with('-') && !arg.empty()) {
                root = std::filesystem::path(std::string(arg));
                break;
            }
        }

        project::info const info = project::detect(root, v.env());
        publish_project(info, v);

        {
            std::string const dana_yield_chunk(project::summary_line(info));
            co_yield std::string_view(dana_yield_chunk);
        }
        co_yield std::string_view("\n");

        if (!info.languages.empty()) {
            {
                std::string const dana_yield_chunk("languages: ");
                co_yield std::string_view(dana_yield_chunk);
            }
            for (std::size_t i = 0; i < info.languages.size(); ++i) {
                if (i != 0) {
                    {
                        std::string const dana_yield_chunk(", ");
                        co_yield std::string_view(dana_yield_chunk);
                    }
                }
                {
                    std::string const dana_yield_chunk(project::to_string(info.languages[i]));
                    co_yield std::string_view(dana_yield_chunk);
                }
            }
            co_yield std::string_view("\n");
        }
        if (info.build_dir) {
            {
                std::string const dana_yield_chunk("build dir: " + info.build_dir->string() + "\n");
                co_yield std::string_view(dana_yield_chunk);
            }
        }
        if (info.tools.universal_ctags) {
            {
                std::string const dana_yield_chunk("ctags: yes\n");
                co_yield std::string_view(dana_yield_chunk);
            }
        }
        if (info.tools.compile_commands) {
            {
                std::string const dana_yield_chunk("compile commands: yes\n");
                co_yield std::string_view(dana_yield_chunk);
            }
        }
    }

    static void render_help_project(std::ostream& os) {
        os << R"EOF(Usage: prompt project [ROOT]

Detects the project shape at ROOT (the git root by default) and publishes it as
the `project.*` facts for later segments. Prints a compact summary.

Detected: languages (by tracked-file count), build system, package manager, test
framework, build directory and the presence of ctags/clangd tooling.

Options:
  -h, --help  Show this help
)EOF";
    }

    DANA_TOOL({
      .name           = "project",
      .summary        = "Detects the project shape and publishes the `project.*` facts.",
      .render_help_fn = &render_help_project,
      .step_fn        = &execute_project,
      .category       = dana::tool_category::core,
    });

} // namespace dana
