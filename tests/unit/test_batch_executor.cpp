// Batch executor seam: deterministic inline ordering and fork argv-order results.

#include "../../runtime/batch_executor.hpp"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    dana::segment_outcome make_outcome(std::string text) {
        dana::segment_outcome outcome;
        outcome.out = std::move(text);
        return outcome;
    }

    void test_inline_executor_order() {
        std::vector<std::string>     order;
        std::vector<dana::batch_job> jobs;
        for (int i = 0; i < 3; ++i) {
            dana::batch_job job;
            job.name = "job";
            job.run  = [&, i] {
                order.push_back(std::to_string(i));
                return make_outcome(std::to_string(i));
            };
            jobs.push_back(std::move(job));
        }
        dana::inline_batch_executor executor;
        auto const                  outcomes = executor.run(jobs);
        check(order.size() == 3 && order[0] == "0" && order[1] == "1" && order[2] == "2",
              "inline executor runs in argv order");
        check(outcomes.size() == 3 && outcomes[0].out == "0" && outcomes[2].out == "2",
              "inline executor returns outcomes in argv order");
    }

    void test_precomputed_skips_run() {
        bool            ran = false;
        dana::batch_job job;
        job.name            = "help";
        job.has_precomputed = true;
        job.precomputed     = make_outcome("help text");
        job.run             = [&] {
            ran = true;
            return make_outcome("ran");
        };
        dana::inline_batch_executor executor;
        auto const                  outcomes = executor.run(std::span<dana::batch_job const>(&job, 1));
        check(!ran, "precomputed job does not run");
        check(outcomes.size() == 1 && outcomes[0].out == "help text", "precomputed outcome returned");
    }

    void test_fork_executor_order() {
        std::vector<dana::batch_job> jobs;
        for (int i = 0; i < 3; ++i) {
            dana::batch_job job;
            job.name = "job" + std::to_string(i);
            job.run  = [i] {
                return make_outcome("out" + std::to_string(i));
            };
            jobs.push_back(std::move(job));
        }
        dana::fork_batch_executor executor;
        auto const                outcomes = executor.run(jobs);
        check(outcomes.size() == 3, "fork executor returns one outcome per job");
        if (outcomes.size() == 3) {
            check(outcomes[0].out == "out0" && outcomes[1].out == "out1" && outcomes[2].out == "out2",
                  "fork executor preserves argv order");
        }
    }

} // namespace

int main() {
    test_inline_executor_order();
    test_precomputed_skips_run();
    test_fork_executor_order();

    if (failures != 0) {
        std::cerr << failures << " batch executor test(s) failed\n";
        return 1;
    }
    std::cout << "batch executor tests passed\n";
    return 0;
}
