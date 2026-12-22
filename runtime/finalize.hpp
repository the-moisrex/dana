#pragma once

// The post-chain hook runner: one place that calls every prompt's optional
// `finalize` hook with the final chain facts/text, deduplicated by descriptor.
// `.commit +apply` is the only user today; the dispatcher no longer owns any
// tool-specific post-chain work.

#include "stage.hpp"
#include "tool_descriptor.hpp"

#include <span>
#include <string_view>

namespace dana {

    // todo: finalizers are no longer needed, remove them completely; we can easily replace it with `ctx.post_next_sink()`; allowing the tool to `co_await` on it, and then do whatever they need to after that which would essentially be the same as finalizers.

    // One segment that may have a post-chain hook: its descriptor and the args
    // that prompt actually saw (a sink's shared flags already stripped).
    struct [[nodiscard]] finalize_target {
        tool_descriptor const* desc = nullptr;
        text::string_views     args;
    };

    // Run each target's `finalize` hook once, in order, skipping duplicates and
    // null hooks. `env`/`known`/`text`/`incomplete` are shared by every target;
    // each target supplies its own args. Errors are printed to stderr (a
    // `tool_error` keeps its exit code; any other exception maps to 1) and the
    // first non-zero status is returned, or 0 when every hook succeeded.
    int run_finalizers(
      std::span<finalize_target const> targets,
      environment const&               env,
      facts const&                     known,
      std::string_view                 text,
      bool                             incomplete);

} // namespace dana
