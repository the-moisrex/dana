#pragma once

// Compatibility shim: the coroutine primitive now lives in `runtime/co_task.hpp`
// as `dana::co_task<T>`. Existing agent code keeps using `dana::agents::task<T>`
// and `dana::agents::sync_wait`.

#include "../runtime/co_task.hpp"

namespace dana::agents {

    // todo: remove this file, it's residuals of the past

    template <typename T>
    using task = dana::co_task<T>;

    using dana::sync_wait;

} // namespace dana::agents
