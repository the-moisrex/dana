#include "batch_executor.hpp"

#include <utility>

namespace dana {

    std::vector<segment_outcome> inline_batch_executor::run(std::span<batch_job const> const jobs) {
        std::vector<segment_outcome> outcomes;
        outcomes.reserve(jobs.size());
        for (auto const& job : jobs) {
            if (job.has_precomputed) {
                outcomes.push_back(job.precomputed);
            } else if (job.run) {
                outcomes.push_back(job.run());
            } else {
                outcomes.emplace_back();
            }
        }
        return outcomes;
    }

    batch_executor& default_batch_executor() {
        static inline_batch_executor instance;
        return instance;
    }

} // namespace dana
