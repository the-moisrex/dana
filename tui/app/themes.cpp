#include "../../core/state.hpp"
#include "../ui/theme.hpp"
#include "app.hpp"

namespace dana::tui {

    namespace {

        constexpr std::string_view kThemeStorageKey = "tui.theme.v1";

    } // namespace

    void app::apply_theme(std::string_view name, bool persist) {
        if (!has_theme(name)) {
            return;
        }
        theme_      = make_theme(name);
        theme_name_ = std::string(name);
        if (persist) {
            std::string error;
            (void) state::kv_set(kThemeStorageKey, theme_name_, error);
        }
    }

} // namespace dana::tui
