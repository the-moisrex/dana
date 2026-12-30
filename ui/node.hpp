#pragma once

// Type-erased child handle for nested components. A component aggregate can
// hold `std::vector<node>` children without knowing their concrete types.

#include "base.hpp"

#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace dana::ui {

    class node {
        struct concept_t {
            virtual ~concept_t() = default;

            virtual std::string_view kind() const noexcept     = 0;
            virtual bool             ui_only() const noexcept  = 0;
            virtual std::string      text() const              = 0;
            virtual wire_component   lower(sink& target) const = 0;
        };

        template <component C>
        struct model final : concept_t {
            C value;

            explicit model(C v) : value(std::move(v)) {}

            std::string_view kind() const noexcept override {
                return kind_of<C>();
            }

            bool ui_only() const noexcept override {
                return is_ui_only_v<C>;
            }

            std::string text() const override {
                return render_text(value);
            }

            wire_component lower(sink& target) const override {
                return to_wire(value, target);
            }
        };

        std::shared_ptr<concept_t const> impl_;

      public:
        node() = default;

        template <component C>
            requires(!std::same_as<std::remove_cvref_t<C>, node>)
        explicit node(C value) : impl_(std::make_shared<model<std::remove_cvref_t<C>>>(std::move(value))) {}

        [[nodiscard]] explicit operator bool() const noexcept {
            return impl_ != nullptr;
        }

        [[nodiscard]] std::string_view kind() const noexcept {
            return impl_ ? impl_->kind() : std::string_view{};
        }

        [[nodiscard]] bool ui_only() const noexcept {
            return impl_ && impl_->ui_only();
        }

        [[nodiscard]] std::string text() const {
            return impl_ ? impl_->text() : std::string{};
        }

        [[nodiscard]] wire_component lower(sink& target) const {
            return impl_ ? impl_->lower(target) : wire_component{};
        }
    };

    template <>
    inline constexpr bool is_node_v<node> = true;

} // namespace dana::ui
