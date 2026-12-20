#pragma once

#include <string_view>
#include <variant>

namespace dana {

    // Typed output/input events. The C++ type is the discriminator; future
    // structured events (progress, artifact, ...) become new structs and new
    // variant alternatives without adding a runtime kind enum.
    struct [[nodiscard]] out_event {
        std::string_view text;
    };

    struct [[nodiscard]] err_event {
        std::string_view text;
    };

    struct [[nodiscard]] input_event {
        std::string_view text;
    };

    using output_event = std::variant<out_event, err_event>;

    [[nodiscard]] inline out_event out(std::string_view const text) noexcept {
        return out_event{text};
    }

    [[nodiscard]] inline err_event err(std::string_view const text) noexcept {
        return err_event{text};
    }

} // namespace dana
