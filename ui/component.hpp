#pragma once

// UI components: plain data values with optional typed callbacks.
//
// A component is an aggregate whose fields are either serializable data or a
// `std::copyable_function<void(Args...)>` action. The transport binds actions
// to opaque tokens and invokes them later; tools only see the typed signature.

#include "codec.hpp"
#include "emitted.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace dana::ui {

    enum struct severity : std::uint8_t {
        info,
        success,
        warning,
        error,
    };

    enum struct align : std::uint8_t {
        left,
        right,
        center,
    };

    template <>
    struct codec<severity> {
        static nlohmann::json encode(severity value) {
            switch (value) {
                case severity::info: return "info";
                case severity::success: return "success";
                case severity::warning: return "warning";
                case severity::error: return "error";
            }
            return "info";
        }

        static severity decode(nlohmann::json const& json) {
            auto const text = json.get<std::string>();
            if (text == "success") {
                return severity::success;
            }
            if (text == "warning") {
                return severity::warning;
            }
            if (text == "error") {
                return severity::error;
            }
            return severity::info;
        }
    };

    template <>
    struct codec<align> {
        static nlohmann::json encode(align value) {
            switch (value) {
                case align::left: return "left";
                case align::right: return "right";
                case align::center: return "center";
            }
            return "left";
        }

        static align decode(nlohmann::json const& json) {
            auto const text = json.get<std::string>();
            if (text == "right") {
                return align::right;
            }
            if (text == "center") {
                return align::center;
            }
            return align::left;
        }
    };

    // ---- actions -----------------------------------------------------------

    template <class T>
    inline constexpr bool is_action_v = false;

    template <class... Args>
    inline constexpr bool is_action_v<std::copyable_function<void(Args...)>> = true;

    template <class... Args>
    std::tuple<std::decay_t<Args>...> decode_args(nlohmann::json const& payload) {
        if constexpr (sizeof...(Args) == 1) {
            return std::tuple<std::decay_t<Args>...>{decode<std::decay_t<Args>>(payload)...};
        } else {
            auto const count = static_cast<std::size_t>(payload.size());
            if (!payload.is_array() || count != sizeof...(Args)) {
                throw std::invalid_argument("action payload arity mismatch");
            }
            return [&]<std::size_t... I>(std::index_sequence<I...>) {
                return std::tuple<std::decay_t<Args>...>{decode<std::decay_t<Args>>(payload.at(I))...};
            }(std::index_sequence_for<Args...>{});
        }
    }

    template <class... Args>
    std::function<void(nlohmann::json const&)> bind_action(std::copyable_function<void(Args...)> fn) {
        static_assert((serializable<Args> && ...), "action payload must be serializable");
        return [fn](nlohmann::json const& payload) mutable {
            if constexpr (sizeof...(Args) == 0) {
                fn();
            } else if constexpr (sizeof...(Args) == 1) {
                fn(decode<std::tuple_element_t<0, std::tuple<Args...>>>(payload));
            } else {
                std::apply(fn, decode_args<Args...>(payload));
            }
        };
    }

    // ---- components --------------------------------------------------------

    struct markdown {
        std::string text;
    };

    struct alert {
        severity    level = severity::info;
        std::string title;
        std::string body;
    };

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

    struct notification {
        std::string                    title;
        std::string                    body;
        severity                       level = severity::info;
        std::copyable_function<void()> on_click;
        std::copyable_function<void()> on_close;
    };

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

    template <class T>
    concept component = std::is_aggregate_v<std::remove_cvref_t<T>>;

#if !DANA_UI_HAS_REFLECTION
    template <>
    struct fields<markdown> {
        [[maybe_unused]] static constexpr std::string_view kind = "markdown";

        static auto get() {
            return std::tuple{
              field{"text", &markdown::text}
            };
        }
    };

    template <>
    struct fields<alert> {
        [[maybe_unused]] static constexpr std::string_view kind = "alert";

        static auto get() {
            return std::tuple{
              field{"level", &alert::level},
              field{"title", &alert::title},
              field{ "body",  &alert::body},
            };
        }
    };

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
    struct fields<notification> {
        [[maybe_unused]] static constexpr std::string_view kind = "notification";

        static auto get() {
            return std::tuple{
              field{   "title",    &notification::title},
              field{    "body",     &notification::body},
              field{   "level",    &notification::level},
              field{"on_click", &notification::on_click},
              field{"on_close", &notification::on_close},
            };
        }
    };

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

    // Nested aggregate payloads also need explicit member lists when the
    // compiler cannot reflect them.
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

    // ---- text rendering (CLI and model-facing fallback) --------------------

    inline std::string render_text(markdown const& value) {
        return value.text;
    }

    inline std::string render_text(alert const& value) {
        std::string out;
        if (!value.title.empty()) {
            out += value.title;
            out += '\n';
        }
        out += value.body;
        return out;
    }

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

    inline std::string render_text(notification const& value) {
        std::string out;
        if (!value.title.empty()) {
            out += value.title;
            out += '\n';
        }
        out += value.body;
        return out;
    }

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

    // ---- wire shape and sink ----------------------------------------------

    struct wire_component {
        std::string    kind;
        nlohmann::json data    = nlohmann::json::object();
        nlohmann::json actions = nlohmann::json::object();
    };

    struct sink {
        virtual ~sink() = default;

        // Store a callback and return the opaque token the UI echoes back.
        virtual std::string bind_action(std::function<void(nlohmann::json const&)> handler) = 0;
        virtual void        emit_component(wire_component const& component)                 = 0;
    };

    template <component C>
    wire_component to_wire(C const& value, sink& target) {
        wire_component out{.kind = std::string(kind_of<C>())};
        for_each_member(value, [&](std::string_view name, auto const& member) {
            using M = std::remove_cvref_t<decltype(member)>;
            if constexpr (is_action_v<M>) {
                if (member) {
                    out.actions[std::string(name)] = target.bind_action(bind_action(member));
                }
            } else {
                out.data[std::string(name)] = encode(member);
            }
        });
        return out;
    }

    template <component C>
    void emit(sink& target, C const& value) {
        target.emit_component(to_wire(value, target));
    }

    // Components that exist only for the interactive UI and should not be
    // echoed as plain text when a rich sink is installed.
    template <class T>
    inline constexpr bool is_ui_only_v = false;
    template <>
    inline constexpr bool is_ui_only_v<notification> = true;
    template <>
    inline constexpr bool is_ui_only_v<question> = true;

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
