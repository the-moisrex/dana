#pragma once

// Small constructors for building ui::view trees without verbose aggregate
// initializers.

#include "view.hpp"

#include <string>
#include <utility>

namespace dana::ui {

    inline view make_text(std::vector<text_run> runs, wrap_mode wrap = wrap_mode::wrap) {
        return view{text{.runs = std::move(runs), .wrap = wrap}};
    }

    inline view make_text(std::string value, role style = role::base, text_attr attrs = text_attr::none) {
        return make_text({text_run{.text = std::move(value), .style = style, .attrs = attrs}});
    }

    inline view make_code(std::string source, std::string language = {}) {
        return view{code_block{.source = std::move(source), .language = std::move(language)}};
    }

    inline view make_rule() {
        return view{rule{}};
    }

    inline view make_stack(
      view_list children,
      direction dir = direction::vertical,
      int       gap = 0) {
        return view{stack{.dir = dir, .gap = gap, .children = std::move(children)}};
    }

    inline view make_box(
      box value,
      view child) {
        value.child = view_child{std::move(child)};
        return view{std::move(value)};
    }

    inline view make_fold(
      std::string id,
      view        header,
      view        body,
      bool        default_expanded = false) {
        return view{fold{
          .id               = std::move(id),
          .header           = view_child{std::move(header)},
          .body             = view_child{std::move(body)},
          .default_expanded = default_expanded,
        }};
    }

    inline view make_interactive(action_ref action, view child) {
        return view{interactive{.action = std::move(action), .child = view_child{std::move(child)}}};
    }

    inline view make_interactive(std::string token, view child) {
        return make_interactive(action_ref{.token = std::move(token)}, std::move(child));
    }

    inline view make_spacer(int flex = 1) {
        return view{spacer{.flex = flex}};
    }

} // namespace dana::ui
