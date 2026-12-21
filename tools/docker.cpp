#include "../core/fs.hpp"
#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace dana {

    static void execute_docker_impl(basic_context& v) {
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
                output += embed_file_block(path, opts, v.api_mode());
            } else [[unlikely]] {
                error += std::format("Warning: File '{}' not found.\n", file);
            }
        }

        v.out()               = std::move(output);
        v.diagnostic_buffer() = std::move(error);
    }

    static node_task execute_docker(basic_context& ctx) {
        execute_docker_impl(ctx);
        co_return;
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
      .render_help_fn = &render_help_docker,
      .step_fn        = &execute_docker,
      .category       = dana::tool_category::code,
    });

} // namespace dana
