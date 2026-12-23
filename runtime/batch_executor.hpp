#pragma once

// Batch execution seam. Jobs run in-process in argv order; the seam remains so
// tests can substitute another executor without changing dispatcher ordering or
// merge rules.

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

    [[nodiscard]] batch_executor& default_batch_executor();

} // namespace dana
