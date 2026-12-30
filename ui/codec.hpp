#pragma once

// JSON codecs for component fields and action payloads.
//
// Library types need explicit specializations (their internals are not
// reflectable). Aggregates are encoded/decoded generically through
// `for_each_member`, so a new payload struct needs no codec.

#include "reflect.hpp"

#include <concepts>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace dana::ui {

    template <class T, class Enable = void>
    struct codec;

    template <class T>
    concept serializable = requires(T const& value, nlohmann::json const& json) {
        { codec<std::remove_cvref_t<T>>::encode(value) } -> std::same_as<nlohmann::json>;
        { codec<std::remove_cvref_t<T>>::decode(json) } -> std::same_as<std::remove_cvref_t<T>>;
    };

    template <>
    struct codec<bool> {
        static nlohmann::json encode(bool value) {
            return value;
        }

        static bool decode(nlohmann::json const& json) {
            return json.get<bool>();
        }
    };

    template <std::integral T>
    struct codec<T> {
        static nlohmann::json encode(T value) {
            return value;
        }

        static T decode(nlohmann::json const& json) {
            return json.get<T>();
        }
    };

    template <std::floating_point T>
    struct codec<T> {
        static nlohmann::json encode(T value) {
            return value;
        }

        static T decode(nlohmann::json const& json) {
            return json.get<T>();
        }
    };

    template <>
    struct codec<std::string> {
        static nlohmann::json encode(std::string const& value) {
            return value;
        }

        static std::string decode(nlohmann::json const& json) {
            return json.get<std::string>();
        }
    };

    template <>
    struct codec<std::string_view> {
        static nlohmann::json encode(std::string_view value) {
            return std::string(value);
        }

        static std::string decode(nlohmann::json const& json) {
            return json.get<std::string>();
        }
    };

    template <class T>
    struct codec<std::optional<T>> {
        static nlohmann::json encode(std::optional<T> const& value) {
            if (!value) {
                return nullptr;
            }
            return codec<T>::encode(*value);
        }

        static std::optional<T> decode(nlohmann::json const& json) {
            if (json.is_null()) {
                return std::nullopt;
            }
            return codec<T>::decode(json);
        }
    };

    template <class T>
    struct codec<std::vector<T>> {
        static nlohmann::json encode(std::vector<T> const& value) {
            auto out = nlohmann::json::array();
            for (auto const& item : value) {
                out.push_back(codec<T>::encode(item));
            }
            return out;
        }

        static std::vector<T> decode(nlohmann::json const& json) {
            std::vector<T> out;
            if (!json.is_array()) {
                return out;
            }
            out.reserve(json.size());
            for (auto const& item : json) {
                out.push_back(codec<T>::decode(item));
            }
            return out;
        }
    };

    // Aggregates are reflected member by member. This is the only generic
    // codec; it covers component payload structs without a specialization.
    template <class T>
        requires std::is_aggregate_v<T>
    struct codec<T> {
        static nlohmann::json encode(T const& value) {
            auto out = nlohmann::json::object();
            for_each_member(value, [&](std::string_view name, auto const& member) {
                out[std::string(name)] = codec<std::remove_cvref_t<decltype(member)>>::encode(member);
            });
            return out;
        }

        static T decode(nlohmann::json const& json) {
            T out{};
            if (!json.is_object()) {
                return out;
            }
            for_each_member(out, [&](std::string_view name, auto& member) {
                auto const it = json.find(std::string(name));
                if (it == json.end()) {
                    return;
                }
                using M = std::remove_cvref_t<decltype(member)>;
                member  = codec<M>::decode(*it);
            });
            return out;
        }
    };

    template <class T>
    nlohmann::json encode(T const& value) {
        return codec<std::remove_cvref_t<T>>::encode(value);
    }

    template <class T>
    T decode(nlohmann::json const& json) {
        return codec<std::remove_cvref_t<T>>::decode(json);
    }

} // namespace dana::ui
