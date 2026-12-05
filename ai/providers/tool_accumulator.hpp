#pragma once

// Accumulate an OpenAI-compatible stream's `delta.tool_calls` into complete
// calls. The wire format is fragmented: the first chunk for a call carries its
// `id` and `function.name`, later chunks carry pieces of `function.arguments`,
// and several calls may be interleaved by `index`. Nothing is executable until
// the stream reaches a valid terminal signal and `finish()` has parsed every
// argument string; a malformed or incomplete call is a protocol error.

#include "provider.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace dana::ai {

    class [[nodiscard]] tool_call_accumulator {
      public:
        // Feed one `delta.tool_calls` array. A non-array is ignored (the adapter
        // decides whether that is an error). Returns false when an entry is not
        // an object or has no usable `function`.
        bool feed(nlohmann::json const& delta_tool_calls);

        // Parse the accumulated arguments into complete calls, in `index` order.
        // Throws std::runtime_error when a call has no name or its arguments are
        // not a JSON object. An empty argument string means `{}`.
        [[nodiscard]] std::vector<native_call> finish() const;

        [[nodiscard]] bool        empty() const;
        [[nodiscard]] std::size_t size() const;

      private:
        struct partial {
            std::string id;
            std::string name;
            std::string arguments;
        };

        std::map<std::int64_t, partial> calls_;
        std::vector<std::int64_t>       order_;
    };

} // namespace dana::ai
