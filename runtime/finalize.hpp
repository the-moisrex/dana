#pragma once

// The post-chain hook runner: one place that calls every prompt's optional
// `finalize` hook with the final chain facts/text, deduplicated by descriptor.
// `.commit +apply` is the only user today; the dispatcher no longer owns any
// tool-specific post-chain work.

#include "prompt_registry.hpp"
#include "stage.hpp"

#include <span>
#include <string_view>

namespace dana {

    // One segment that may have a post-chain hook: its descriptor and the args
    // that prompt actually saw (a sink's shared flags already stripped).
    struct [[nodiscard]] finalize_target {
        prompt_descriptor const* desc = nullptr;
        text::string_views       args;
    };

    // Run each target's `finalize` hook once, in order, skipping duplicates and
    // null hooks. `env`/`known`/`text`/`incomplete` are shared by every target;
    // each target supplies its own args. Errors are printed to stderr (a
    // `prompt_error` keeps its exit code; any other exception maps to 1) and the
    // first non-zero status is returned, or 0 when every hook succeeded.
    int run_finalizers(
      std::span<finalize_target const> targets,
      environment const&               env,
      facts const&                     known,
      std::string_view                 text,
      bool                             incomplete);

} // namespace dana
