#pragma once

// Shared UI component infrastructure: enums, action traits, the sink
// interface, and the wire lowering that turns a component aggregate into
// serialized data plus opaque action tokens.
//
// Component types live in `ui/components/<name>.hpp`; include
// `ui/component.hpp` for the umbrella that also provides `make_emitted`.

#include "codec.hpp"
#include "reflect.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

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

    template <class T>
    concept component = std::is_aggregate_v<std::remove_cvref_t<T>>;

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
    // echoed as plain text when a rich sink is installed. Component headers
    // specialize this for their type.
    template <class T>
    inline constexpr bool is_ui_only_v = false;

} // namespace dana::ui
