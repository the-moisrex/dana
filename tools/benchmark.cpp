#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace dana {

    static void execute_benchmark_impl(basic_context& v) {
        auto opts = file_options_or_throw(v);

        std::string output = R"PROMPT(You are a performance engineering expert.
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

        std::string error;
        auto        sources = collect_file_args(v);
        for (auto const& file : sources.files) {
            output += embed_file_block(file, opts, v.api_mode());
        }
        warn_missing_files(error, sources.missing);

        v.out()               = std::move(output);
        v.diagnostic_buffer() = std::move(error);
    }

    static node_task execute_benchmark(basic_context& ctx) {
        execute_benchmark_impl(ctx);
        co_return;
    }

    static void render_help_benchmark(std::ostream& os) {
        os << file_usage_help("benchmark") << R"EOF(
Performance benchmarking prompt.
Analyzes code and suggests concrete benchmarks to measure performance.

Options:
)EOF" << file_options_help("the embedded context");
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "benchmark",
      .summary        = "Performance benchmarking prompt. Analyzes code and suggests concrete "
                        "benchmarks to measure performance.",
      .render_help_fn = &render_help_benchmark,
      .step_fn        = &execute_benchmark,
      .category       = dana::tool_category::code,
    });

} // namespace dana
