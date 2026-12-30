#pragma once

#include "../base.hpp"

#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace dana::ui {

    struct question {
        struct option {
            std::string label;
            std::string description;
        };

        struct item {
            std::string         header;
            std::string         question;
            std::vector<option> options;
            bool                multiple = false;
        };

        struct answer {
            std::vector<std::vector<std::string>> selected;
            std::vector<std::string>              custom;
        };

        std::vector<item>                    items;
        std::copyable_function<void(answer)> on_submit;
        std::copyable_function<void()>       on_cancel;
    };

    template <>
    inline constexpr bool is_component_v<question> = true;

#if !DANA_UI_HAS_REFLECTION
    template <>
    struct fields<question> {
        [[maybe_unused]] static constexpr std::string_view kind = "question";

        static auto get() {
            return std::tuple{
              field{    "items",     &question::items},
              field{"on_submit", &question::on_submit},
              field{"on_cancel", &question::on_cancel},
            };
        }
    };

    template <>
    struct fields<question::option> {
        [[maybe_unused]] static constexpr std::string_view kind = "option";

        static auto get() {
            return std::tuple{
              field{      "label",       &question::option::label},
              field{"description", &question::option::description},
            };
        }
    };

    template <>
    struct fields<question::item> {
        [[maybe_unused]] static constexpr std::string_view kind = "item";

        static auto get() {
            return std::tuple{
              field{  "header",   &question::item::header},
              field{"question", &question::item::question},
              field{ "options",  &question::item::options},
              field{"multiple", &question::item::multiple},
            };
        }
    };

    template <>
    struct fields<question::answer> {
        [[maybe_unused]] static constexpr std::string_view kind = "answer";

        static auto get() {
            return std::tuple{
              field{"selected", &question::answer::selected},
              field{  "custom",   &question::answer::custom},
            };
        }
    };
#endif

    template <>
    inline constexpr bool is_ui_only_v<question> = true;

    inline std::string render_text(question const& value) {
        std::string out;
        for (auto const& item : value.items) {
            if (!item.header.empty()) {
                out += item.header;
                out += '\n';
            }
            out += item.question;
            out += '\n';
            for (auto const& option : item.options) {
                out += "  - ";
                out += option.label;
                if (!option.description.empty()) {
                    out += ": ";
                    out += option.description;
                }
                out += '\n';
            }
        }
        return out;
    }

} // namespace dana::ui
