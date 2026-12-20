#pragma once

// Batch execution seam. Production keeps the existing fork-based parallel
// executor as the default; tests can use the deterministic inline executor to
// prove argv-order merging and filter-first ordering without processes.

#include "wire.hpp"

#include <functional>
#include <span>
#include <string_view>
#include <vector>

namespace dana {

    struct [[nodiscard]] batch_job {
        std::string_view                 name;
        std::function<segment_outcome()> run;
        // Precomputed outcomes (e.g. `--help`) are returned in place without
        // forking or running `run`.
        bool            has_precomputed = false;
        segment_outcome precomputed;
    };

    struct [[nodiscard]] batch_executor {
        batch_executor()                                 = default;
        batch_executor(batch_executor const&)            = delete;
        batch_executor& operator=(batch_executor const&) = delete;
        virtual ~batch_executor()                        = default;

        [[nodiscard]] virtual std::vector<segment_outcome> run(std::span<batch_job const> jobs) = 0;
    };

    // Runs jobs one by one in argv order.
    struct [[nodiscard]] inline_batch_executor final : batch_executor {
        [[nodiscard]] std::vector<segment_outcome> run(std::span<batch_job const> jobs) override;
    };

    // Existing production behavior: one forked child per job, outcomes decoded
    // in argv order.
    struct [[nodiscard]] fork_batch_executor final : batch_executor {
        [[nodiscard]] std::vector<segment_outcome> run(std::span<batch_job const> jobs) override;
    };

    [[nodiscard]] batch_executor& default_batch_executor();

} // namespace dana
