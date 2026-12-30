#pragma once

// Backend-neutral presentation tree. Views are value-semantic, contain no
// callbacks or terminal details, and are serialized to JSON for ACP.
//
// Recursive children use std::indirect so `view` has a finite size while
// remaining deeply copyable.

#include "style.hpp"

#include <cstddef>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace dana::ui {

    struct view;
    using view_child = std::indirect<view>;
    using view_list  = std::vector<view>;

    enum class wrap_mode : std::uint8_t {
        wrap,
        preformatted,
        inline_text,
    };

    struct action_ref {
        std::string    token;
        nlohmann::json payload = nlohmann::json::object();
    };

    struct stack {
        direction dir = direction::vertical;
        int       gap = 0;
        view_list children;
    };

    struct text {
        std::vector<text_run> runs;
        wrap_mode             wrap = wrap_mode::wrap;
    };

    struct code_block {
        std::string source;
        std::string language;
    };

    struct rule {};

    struct box {
        view_child          child;
        int                 pad_x       = 0;
        int                 pad_y       = 0;
        bool                border      = false;
        std::string         title;
        std::string         gutter;
        role                gutter_style = role::border;
        std::optional<role> background;
    };

    struct grid {
        struct column {
            align alignment = align::left;
            int   flex      = 1;
            int   min_width = 0;
        };

        std::vector<column>    columns;
        std::vector<view_list> rows;
        bool                   border = false;
    };

    struct fold {
        std::string id;
        view_child  header;
        view_child  body;
        bool        default_expanded = false;
    };

    struct interactive {
        action_ref action;
        view_child child;
    };

    struct spacer {
        int flex = 1;
    };

    struct view {
        std::variant<
          stack,
          text,
          code_block,
          rule,
          box,
          grid,
          fold,
          interactive,
          spacer>
          node;
    };

} // namespace dana::ui
