#include "../runtime/tool_descriptor.hpp"

constexpr std::string_view prompt = R"PROMPT(You are a performance engineering expert.
Analyze the provided code and design meaningful benchmarks to measure its performance.

For each benchmark, provide:
1. What to measure (latency, throughput, memory, CPU, I/O)
2. A concrete benchmark implementation in the appropriate framework
   - C++: Google Benchmark
   - Python: timeit, pytest-benchmark
   - JavaScript/TypeScript: bench.js or mitata
   - Go: testing.B
   - Rust: criterion
   - Other: language-appropriate micro-benchmark
3. What variables to vary (input sizes, concurrency levels, data distributions)
4. How to visualize and compare results

Guidelines:
- Benchmark the actual hot paths, not toy examples
- Include warmup iterations
- Account for noise (multiple runs, statistical significance)
- Measure what matters: p50, p95, p99 latency, not just averages
- Compare against a baseline when possible

)PROMPT";

constexpr std::string_view summary =
  R"PROMPT(Performance benchmarking prompt. Analyzes code and suggests concrete benchmarks to measure performance.)PROMPT";

DANA_TOOL({
  .name           = "benchmark",
  .summary        = summary,
  .render_help_fn = summary | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
