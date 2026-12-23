#pragma once

#include "sink_types.hpp"
#include "stage.hpp"

#include <iosfwd>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    // A sink invocation after the shared flags have been removed. `rest` is what
    // the sink's own implementation (or the tool it calls) should see.
    struct [[nodiscard]] sink_args {
        sink_options                  options;
        std::vector<std::string_view> rest;
        std::string                   error; // empty on success
    };

    // Parse every sink flag the dispatcher owns. Unknown arguments are copied to
    // rest untouched, so provider/sink-specific flags do not need to be listed
    // here. Stops looking for sink flags after `--`.
    sink_args parse_sink_args(text::string_views args);

    // The common Options: block every sink appends to its own help.
    [[nodiscard]] std::string render_sink_help();

    // The `--head N` helper the dispatcher applies to every sink (so the flag is
    // genuinely shared): the first `limit` lines, including their newline; limit 0
    // yields an empty view. It is applied before the redaction legend is prepended.
    [[nodiscard]] std::string_view trim_context_lines(std::string_view text, std::size_t limit);

} // namespace dana
