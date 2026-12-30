#pragma once

// UI components: plain data values with optional typed callbacks.
//
// A component is an aggregate whose fields are either serializable data or a
// `std::copyable_function<void(Args...)>` action. The transport binds actions
// to opaque tokens and invokes them later; tools only see the typed signature.
//
// Each component lives in its own header under `ui/components/`; this umbrella
// pulls them together and defines `make_emitted`.

#include "base.hpp"
#include "components/alert.hpp"
#include "components/box.hpp"
#include "components/cli.hpp"
#include "components/input.hpp"
#include "components/markdown.hpp"
#include "components/notification.hpp"
#include "components/output_box.hpp"
#include "components/question.hpp"
#include "components/table.hpp"
#include "components/thinking.hpp"
#include "emitted.hpp"
#include "node.hpp"

#include <type_traits>

namespace dana::ui {

    // A yielded component is erased into two operations: text for the CLI/model
    // output and a typed dispatch into whichever UI sink is installed.
    template <component C>
    emitted_component make_emitted(C const& value) {
        return emitted_component{
          .text =
            [value] {
                return render_text(value);
            },
          .dispatch =
            [value](sink& target) {
                emit(target, value);
            },
          .ui_only = is_ui_only_v<std::remove_cvref_t<C>>,
        };
    }

} // namespace dana::ui
