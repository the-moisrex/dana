#include "../core/fs.hpp"
#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace dana {

    static void execute_docker(view const& v, result& r) {
        auto const opts  = file_options_or_throw(v);
        auto const files = positional_args(v);

        std::string output =
          "You are a Docker and container infrastructure expert.\nReview the provided Dockerfiles, docker-compose "
          "files, "
          "or container configurations.\n\nFocus on:\n- Security: non-root users, minimal base images, secrets "
          "exposure, "
          "COPY vs ADD\n- Layer optimization: ordering, caching, multi-stage builds, .dockerignore\n- Image size: "
          "unnecessary packages, build artifacts, dev dependencies in production\n- docker-compose: service "
          "dependencies, health checks, resource limits, networking\n- Runtime: signal handling, logging, volume "
          "mounts, "
          "environment variable management\n- Best practices: LABEL metadata, ENTRYPOINT vs CMD, ARG vs ENV\n\nProvide "
          "specific fixes as a git diff. Prioritize security and size improvements.\n\n";

        std::string error;
        for (auto const& file : files) {
            std::filesystem::path const path(file);
            if (is_regular_file(path)) {
                std::string file_name  = path.filename().string();
                output                += std::format("File: {}\n\n```{}\n", file_name, infer_lang(path));
                output                += number_lines(trim_context_nl(read_file(path), opts.head_lines), opts.numbered);
                output                += "\n```\n\n";
            } else [[unlikely]] {
                error += std::format("Warning: File '{}' not found.\n", file);
            }
        }

        r.out = std::move(output);
        r.err = std::move(error);
    }

    static void render_help_docker(std::ostream& os) {
        os << file_usage_help("docker", "[FILE...]", "echo \"task description\"") << R"EOF(
Docker and container review prompt.
Analyzes Dockerfiles, docker-compose files, and container configurations for best practices.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "docker",
      .summary        = "Docker and container review prompt. Analyzes Dockerfiles, docker-compose files, and "
                        "container configurations for best practices.",
      .execute_fn     = &execute_docker,
      .render_help_fn = &render_help_docker,
      .category       = dana::tool_category::code,
    });

} // namespace dana
