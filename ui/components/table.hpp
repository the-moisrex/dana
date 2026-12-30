#pragma once

#include "../base.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace dana::ui {

    struct table {
        struct column {
            std::string header;
            align       alignment = align::left;
        };

        struct cell {
            std::string text;
        };

        std::vector<column>                       columns;
        std::vector<std::vector<cell>>            rows;
        std::copyable_function<void(std::size_t)> on_row_click;
    };

#if !DANA_UI_HAS_REFLECTION
    template <>
    struct fields<table> {
        [[maybe_unused]] static constexpr std::string_view kind = "table";

        static auto get() {
            return std::tuple{
              field{     "columns",      &table::columns},
              field{        "rows",         &table::rows},
              field{"on_row_click", &table::on_row_click},
            };
        }
    };

    template <>
    struct fields<table::column> {
        [[maybe_unused]] static constexpr std::string_view kind = "column";

        static auto get() {
            return std::tuple{
              field{   "header",    &table::column::header},
              field{"alignment", &table::column::alignment},
            };
        }
    };

    template <>
    struct fields<table::cell> {
        [[maybe_unused]] static constexpr std::string_view kind = "cell";

        static auto get() {
            return std::tuple{
              field{"text", &table::cell::text}
            };
        }
    };
#endif

    inline std::string render_text(table const& value) {
        std::vector<std::size_t> widths(value.columns.size(), 0);
        for (std::size_t i = 0; i < value.columns.size(); ++i) {
            widths.at(i) = value.columns.at(i).header.size();
        }
        for (auto const& row : value.rows) {
            for (std::size_t i = 0; i < row.size() && i < widths.size(); ++i) {
                widths.at(i) = std::max(widths.at(i), row.at(i).text.size());
            }
        }
        std::string out;
        auto        append_row = [&](auto&& cell_text) {
            for (std::size_t i = 0; i < value.columns.size(); ++i) {
                if (i != 0) {
                    out += "  ";
                }
                auto const text  = cell_text(i);
                out             += text;
                if (i + 1 < value.columns.size() && text.size() < widths.at(i)) {
                    out.append(widths.at(i) - text.size(), ' ');
                }
            }
            out += '\n';
        };
        append_row([&](std::size_t i) {
            return value.columns.at(i).header;
        });
        for (auto const& row : value.rows) {
            append_row([&](std::size_t i) {
                return i < row.size() ? row.at(i).text : std::string{};
            });
        }
        return out;
    }

} // namespace dana::ui
