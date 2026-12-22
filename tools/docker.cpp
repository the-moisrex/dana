#include "../runtime/tool_descriptor.hpp"

constexpr std::string_view prompt = R"PROMPT(You are a Docker and container infrastructure expert.
Review the provided Dockerfiles, docker-compose files, or container configurations.

Focus on:
- Security: non-root users, minimal base images, secrets exposure, COPY vs ADD
- Layer optimization: ordering, caching, multi-stage builds, .dockerignore
- Image size: unnecessary packages, build artifacts, dev dependencies in production
- docker-compose: service dependencies, health checks, resource limits, networking
- Runtime: signal handling, logging, volume mounts, environment variable management
- Best practices: LABEL metadata, ENTRYPOINT vs CMD, ARG vs ENV

Provide specific fixes as a git diff. Prioritize security and size improvements.

)PROMPT";

constexpr std::string_view summary =
  R"PROMPT(Docker and container review prompt. Analyzes Dockerfiles, docker-compose files, and container configurations for best practices.)PROMPT";

DANA_TOOL({
  .name           = "docker",
  .summary        = summary,
  .render_help_fn = summary | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
