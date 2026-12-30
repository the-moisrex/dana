#pragma once

// Type-erased yielded component, kept free of reflection/JSON so the coroutine
// promise can store it without pulling the component layer into every TU.

#include <functional>
#include <string>

namespace dana::ui {

    struct sink;

    struct emitted_component {
        std::function<std::string()> text;
        std::function<void(sink&)>   dispatch;
        bool                         ui_only = false;
    };

} // namespace dana::ui
