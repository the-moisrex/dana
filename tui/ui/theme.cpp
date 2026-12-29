#include "theme.hpp"

#include <algorithm>
#include <array>
#include <span>

namespace dana::tui {

    namespace {

        theme midnight_theme() {
            theme value;
            value.bg               = color::rgb(0x0B, 0x0E, 0x14);
            value.panel            = color::rgb(0x11, 0x15, 0x1C);
            value.surface          = color::rgb(0x1B, 0x21, 0x2A);
            value.fg               = color::rgb(0xC7, 0xCC, 0xD6);
            value.muted            = color::rgb(0x6B, 0x72, 0x80);
            value.accent           = color::rgb(0x7A, 0xA2, 0xF7);
            value.user             = color::rgb(0x9E, 0xCE, 0x6A);
            value.assistant        = color::rgb(0xC7, 0xCC, 0xD6);
            value.tool             = color::rgb(0xE0, 0xAF, 0x68);
            value.success          = color::rgb(0x9E, 0xCE, 0x6A);
            value.warning          = color::rgb(0xE5, 0xC0, 0x7B);
            value.error            = color::rgb(0xF7, 0x76, 0x8E);
            value.border           = color::rgb(0x2A, 0x2F, 0x3A);
            value.code_bg          = color::rgb(0x16, 0x1B, 0x22);
            value.code_fg          = color::rgb(0x7D, 0xC7, 0xE0);
            value.link             = color::rgb(0x6C, 0xB6, 0xF0);
            value.quote            = color::rgb(0x9A, 0xA3, 0xB2);
            value.selection        = color::rgb(0x1F, 0x2A, 0x3D);
            value.thinking         = color::rgb(0x56, 0x5F, 0x6E);
            value.syn_keyword      = color::rgb(0xC7, 0x92, 0xEA);
            value.syn_type         = color::rgb(0xFF, 0xCB, 0x6B);
            value.syn_string       = color::rgb(0xC3, 0xE8, 0x8D);
            value.syn_number       = color::rgb(0xF7, 0x8C, 0x6C);
            value.syn_comment      = color::rgb(0x5C, 0x67, 0x73);
            value.syn_function     = color::rgb(0x82, 0xAA, 0xFF);
            value.syn_operator     = color::rgb(0x89, 0xDD, 0xFF);
            value.syn_constant     = color::rgb(0xF7, 0x8C, 0x6C);
            value.syn_variable     = color::rgb(0xC7, 0xCC, 0xD6);
            value.syn_property     = color::rgb(0xB2, 0xCC, 0xD6);
            value.syn_preprocessor = color::rgb(0xC7, 0x92, 0xEA);
            value.syn_tag          = color::rgb(0xF0, 0x71, 0x78);
            value.syn_attribute    = color::rgb(0xFF, 0xCB, 0x6B);
            value.syn_added        = color::rgb(0x9E, 0xCE, 0x6A);
            value.syn_removed      = color::rgb(0xF7, 0x76, 0x8E);
            return value;
        }

        theme light_theme() {
            theme value;
            value.bg               = color::rgb(0xF6, 0xF7, 0xF9);
            value.panel            = color::rgb(0xEC, 0xEE, 0xF2);
            value.surface          = color::rgb(0xFF, 0xFF, 0xFF);
            value.fg               = color::rgb(0x1F, 0x23, 0x28);
            value.muted            = color::rgb(0x6E, 0x77, 0x81);
            value.accent           = color::rgb(0x09, 0x69, 0xDA);
            value.user             = color::rgb(0x1A, 0x7F, 0x37);
            value.assistant        = color::rgb(0x1F, 0x23, 0x28);
            value.tool             = color::rgb(0x9A, 0x67, 0x00);
            value.success          = color::rgb(0x1A, 0x7F, 0x37);
            value.warning          = color::rgb(0x9A, 0x67, 0x00);
            value.error            = color::rgb(0xCF, 0x22, 0x2E);
            value.border           = color::rgb(0xD0, 0xD7, 0xDE);
            value.code_bg          = color::rgb(0xF0, 0xF2, 0xF5);
            value.code_fg          = color::rgb(0x05, 0x50, 0xAE);
            value.link             = color::rgb(0x09, 0x69, 0xDA);
            value.quote            = color::rgb(0x57, 0x60, 0x6A);
            value.selection        = color::rgb(0xDD, 0xE7, 0xF5);
            value.thinking         = color::rgb(0x8C, 0x95, 0x9F);
            value.syn_keyword      = color::rgb(0xA6, 0x26, 0xA4);
            value.syn_type         = color::rgb(0xC1, 0x84, 0x01);
            value.syn_string       = color::rgb(0x50, 0xA1, 0x4F);
            value.syn_number       = color::rgb(0x98, 0x68, 0x01);
            value.syn_comment      = color::rgb(0xA0, 0xA1, 0xA7);
            value.syn_function     = color::rgb(0x40, 0x78, 0xF2);
            value.syn_operator     = color::rgb(0x01, 0x84, 0xBC);
            value.syn_constant     = color::rgb(0x98, 0x68, 0x01);
            value.syn_variable     = color::rgb(0x38, 0x3A, 0x42);
            value.syn_property     = color::rgb(0x40, 0x78, 0xF2);
            value.syn_preprocessor = color::rgb(0xA6, 0x26, 0xA4);
            value.syn_tag          = color::rgb(0xE4, 0x56, 0x49);
            value.syn_attribute    = color::rgb(0x98, 0x68, 0x01);
            value.syn_added        = color::rgb(0x50, 0xA1, 0x4F);
            value.syn_removed      = color::rgb(0xE4, 0x56, 0x49);
            return value;
        }

        theme nord_theme() {
            theme value;
            value.bg               = color::rgb(0x2E, 0x34, 0x40);
            value.panel            = color::rgb(0x3B, 0x42, 0x52);
            value.surface          = color::rgb(0x43, 0x4C, 0x5E);
            value.fg               = color::rgb(0xD8, 0xDE, 0xE9);
            value.muted            = color::rgb(0x7B, 0x88, 0xA1);
            value.accent           = color::rgb(0x88, 0xC0, 0xD0);
            value.user             = color::rgb(0xA3, 0xBE, 0x8C);
            value.assistant        = color::rgb(0xE5, 0xE9, 0xF0);
            value.tool             = color::rgb(0xEB, 0xCB, 0x8B);
            value.success          = color::rgb(0xA3, 0xBE, 0x8C);
            value.warning          = color::rgb(0xEB, 0xCB, 0x8B);
            value.error            = color::rgb(0xBF, 0x61, 0x6A);
            value.border           = color::rgb(0x4C, 0x56, 0x6A);
            value.code_bg          = color::rgb(0x2B, 0x30, 0x3B);
            value.code_fg          = color::rgb(0x8F, 0xBC, 0xBB);
            value.link             = color::rgb(0x81, 0xA1, 0xC1);
            value.quote            = color::rgb(0x9A, 0xA5, 0xB4);
            value.selection        = color::rgb(0x4C, 0x56, 0x6A);
            value.thinking         = color::rgb(0x6D, 0x7A, 0x96);
            value.syn_keyword      = color::rgb(0x81, 0xA1, 0xC1);
            value.syn_type         = color::rgb(0x8F, 0xBC, 0xBB);
            value.syn_string       = color::rgb(0xA3, 0xBE, 0x8C);
            value.syn_number       = color::rgb(0xB4, 0x8E, 0xAD);
            value.syn_comment      = color::rgb(0x61, 0x6E, 0x88);
            value.syn_function     = color::rgb(0x88, 0xC0, 0xD0);
            value.syn_operator     = color::rgb(0x81, 0xA1, 0xC1);
            value.syn_constant     = color::rgb(0xB4, 0x8E, 0xAD);
            value.syn_variable     = color::rgb(0xD8, 0xDE, 0xE9);
            value.syn_property     = color::rgb(0x8F, 0xBC, 0xBB);
            value.syn_preprocessor = color::rgb(0x5E, 0x81, 0xAC);
            value.syn_tag          = color::rgb(0x81, 0xA1, 0xC1);
            value.syn_attribute    = color::rgb(0x8F, 0xBC, 0xBB);
            value.syn_added        = color::rgb(0xA3, 0xBE, 0x8C);
            value.syn_removed      = color::rgb(0xBF, 0x61, 0x6A);
            return value;
        }

        theme gruvbox_theme() {
            theme value;
            value.bg               = color::rgb(0x1D, 0x20, 0x21);
            value.panel            = color::rgb(0x28, 0x28, 0x28);
            value.surface          = color::rgb(0x32, 0x30, 0x2F);
            value.fg               = color::rgb(0xEB, 0xDB, 0xB2);
            value.muted            = color::rgb(0x92, 0x83, 0x74);
            value.accent           = color::rgb(0x83, 0xA5, 0x98);
            value.user             = color::rgb(0xB8, 0xBB, 0x26);
            value.assistant        = color::rgb(0xEB, 0xDB, 0xB2);
            value.tool             = color::rgb(0xFA, 0xBD, 0x2F);
            value.success          = color::rgb(0xB8, 0xBB, 0x26);
            value.warning          = color::rgb(0xFA, 0xBD, 0x2F);
            value.error            = color::rgb(0xFB, 0x49, 0x34);
            value.border           = color::rgb(0x3C, 0x38, 0x36);
            value.code_bg          = color::rgb(0x28, 0x28, 0x28);
            value.code_fg          = color::rgb(0x8E, 0xC0, 0x7C);
            value.link             = color::rgb(0x83, 0xA5, 0x98);
            value.quote            = color::rgb(0xA8, 0x99, 0x84);
            value.selection        = color::rgb(0x50, 0x49, 0x45);
            value.thinking         = color::rgb(0x7C, 0x6F, 0x64);
            value.syn_keyword      = color::rgb(0xFB, 0x49, 0x34);
            value.syn_type         = color::rgb(0xFA, 0xBD, 0x2F);
            value.syn_string       = color::rgb(0xB8, 0xBB, 0x26);
            value.syn_number       = color::rgb(0xD3, 0x86, 0x9B);
            value.syn_comment      = color::rgb(0x92, 0x83, 0x74);
            value.syn_function     = color::rgb(0x8E, 0xC0, 0x7C);
            value.syn_operator     = color::rgb(0xFE, 0x80, 0x19);
            value.syn_constant     = color::rgb(0xD3, 0x86, 0x9B);
            value.syn_variable     = color::rgb(0xEB, 0xDB, 0xB2);
            value.syn_property     = color::rgb(0x83, 0xA5, 0x98);
            value.syn_preprocessor = color::rgb(0xFB, 0x49, 0x34);
            value.syn_tag          = color::rgb(0x8E, 0xC0, 0x7C);
            value.syn_attribute    = color::rgb(0xFA, 0xBD, 0x2F);
            value.syn_added        = color::rgb(0xB8, 0xBB, 0x26);
            value.syn_removed      = color::rgb(0xFB, 0x49, 0x34);
            return value;
        }

        theme dracula_theme() {
            theme value;
            value.bg               = color::rgb(0x28, 0x2A, 0x36);
            value.panel            = color::rgb(0x21, 0x22, 0x2C);
            value.surface          = color::rgb(0x34, 0x37, 0x46);
            value.fg               = color::rgb(0xF8, 0xF8, 0xF2);
            value.muted            = color::rgb(0x62, 0x72, 0xA4);
            value.accent           = color::rgb(0xBD, 0x93, 0xF9);
            value.user             = color::rgb(0x50, 0xFA, 0x7B);
            value.assistant        = color::rgb(0xF8, 0xF8, 0xF2);
            value.tool             = color::rgb(0xFF, 0xB8, 0x6C);
            value.success          = color::rgb(0x50, 0xFA, 0x7B);
            value.warning          = color::rgb(0xF1, 0xFA, 0x8C);
            value.error            = color::rgb(0xFF, 0x55, 0x55);
            value.border           = color::rgb(0x44, 0x47, 0x5A);
            value.code_bg          = color::rgb(0x21, 0x22, 0x2C);
            value.code_fg          = color::rgb(0x8B, 0xE9, 0xFD);
            value.link             = color::rgb(0x8B, 0xE9, 0xFD);
            value.quote            = color::rgb(0xBF, 0xBF, 0xBF);
            value.selection        = color::rgb(0x44, 0x47, 0x5A);
            value.thinking         = color::rgb(0x62, 0x72, 0xA4);
            value.syn_keyword      = color::rgb(0xFF, 0x79, 0xC6);
            value.syn_type         = color::rgb(0x8B, 0xE9, 0xFD);
            value.syn_string       = color::rgb(0xF1, 0xFA, 0x8C);
            value.syn_number       = color::rgb(0xBD, 0x93, 0xF9);
            value.syn_comment      = color::rgb(0x62, 0x72, 0xA4);
            value.syn_function     = color::rgb(0x50, 0xFA, 0x7B);
            value.syn_operator     = color::rgb(0xFF, 0x79, 0xC6);
            value.syn_constant     = color::rgb(0xBD, 0x93, 0xF9);
            value.syn_variable     = color::rgb(0xF8, 0xF8, 0xF2);
            value.syn_property     = color::rgb(0x66, 0xD9, 0xEF);
            value.syn_preprocessor = color::rgb(0xFF, 0x79, 0xC6);
            value.syn_tag          = color::rgb(0xFF, 0x79, 0xC6);
            value.syn_attribute    = color::rgb(0x50, 0xFA, 0x7B);
            value.syn_added        = color::rgb(0x50, 0xFA, 0x7B);
            value.syn_removed      = color::rgb(0xFF, 0x55, 0x55);
            return value;
        }

        theme terminal_ansi_theme() {
            theme value;
            value.bg               = color::def();
            value.panel            = color::def();
            value.surface          = color::def();
            value.fg               = color::def();
            value.muted            = color::idx(8);
            value.accent           = color::idx(4);
            value.user             = color::idx(2);
            value.assistant        = color::def();
            value.tool             = color::idx(3);
            value.success          = color::idx(2);
            value.warning          = color::idx(3);
            value.error            = color::idx(1);
            value.border           = color::idx(8);
            value.code_bg          = color::def();
            value.code_fg          = color::idx(6);
            value.link             = color::idx(6);
            value.quote            = color::idx(8);
            value.selection        = color::idx(8);
            value.thinking         = color::idx(8);
            value.syn_keyword      = color::idx(5);
            value.syn_type         = color::idx(6);
            value.syn_string       = color::idx(2);
            value.syn_number       = color::idx(3);
            value.syn_comment      = color::idx(8);
            value.syn_function     = color::idx(4);
            value.syn_operator     = color::idx(6);
            value.syn_constant     = color::idx(3);
            value.syn_variable     = color::def();
            value.syn_property     = color::idx(6);
            value.syn_preprocessor = color::idx(5);
            value.syn_tag          = color::idx(5);
            value.syn_attribute    = color::idx(3);
            value.syn_added        = color::idx(2);
            value.syn_removed      = color::idx(1);
            return value;
        }

        color blend(color const& from, color const& to, double amount) {
            auto const mix = [amount](std::uint8_t a, std::uint8_t b) {
                double const value   = static_cast<double>(a) * (1.0 - amount) + static_cast<double>(b) * amount;
                int const    rounded = static_cast<int>(value + 0.5);
                return static_cast<std::uint8_t>(std::clamp(rounded, 0, 255));
            };
            return color::rgb(mix(from.r, to.r), mix(from.g, to.g), mix(from.b, to.b));
        }

        double luminance(color const& value) {
            return 0.2126 * static_cast<double>(value.r) + 0.7152 * static_cast<double>(value.g) +
                   0.0722 * static_cast<double>(value.b);
        }

        terminal_palette& palette_state() {
            static terminal_palette palette;
            return palette;
        }

    } // namespace

    std::string_view default_theme_name() noexcept {
        return "terminal";
    }

    std::span<theme_entry const> all_themes() noexcept {
        static std::array<theme_entry, 6> const themes{
          {
           {.name = "terminal", .description = "Colors derived from the terminal", .value = terminal_ansi_theme()},
           {.name = "midnight", .description = "Deep blue dark palette", .value = midnight_theme()},
           {.name = "light", .description = "Light background, dark text", .value = light_theme()},
           {.name = "nord", .description = "Cool arctic blue-grey", .value = nord_theme()},
           {.name = "gruvbox", .description = "Warm retro dark palette", .value = gruvbox_theme()},
           {.name = "dracula", .description = "Purple-accented dark palette", .value = dracula_theme()},
           },
        };
        return themes;
    }

    bool has_theme(std::string_view name) noexcept {
        return std::ranges::any_of(all_themes(), [&name](auto const& entry) noexcept {
            return entry.name == name;
        });
    }

    theme make_terminal_theme(terminal_palette const& palette) {
        if (!palette.fg || !palette.bg || palette.fg->type != color::kind::rgb || palette.bg->type != color::kind::rgb)
        {
            return terminal_ansi_theme();
        }

        color const bg   = *palette.bg;
        color const fg   = *palette.fg;
        bool const  dark = luminance(bg) < 128.0;

        auto const ansi = [&palette](std::size_t index, color fallback) {
            if (index < palette.ansi.size() && palette.ansi[index]) {
                return *palette.ansi[index];
            }
            return fallback;
        };

        theme value;
        value.bg               = bg;
        value.fg               = fg;
        value.panel            = blend(bg, fg, dark ? 0.04 : 0.03);
        value.surface          = blend(bg, fg, dark ? 0.08 : 0.05);
        value.muted            = blend(fg, bg, 0.45);
        value.border           = blend(fg, bg, 0.72);
        value.accent           = ansi(4, color::idx(4));
        value.user             = ansi(5, color::idx(5));
        value.assistant        = fg;
        value.tool             = ansi(3, color::idx(3));
        value.success          = ansi(2, color::idx(2));
        value.warning          = ansi(3, color::idx(3));
        value.error            = ansi(1, color::idx(1));
        value.code_bg          = blend(bg, fg, dark ? 0.05 : 0.04);
        value.code_fg          = ansi(6, color::idx(6));
        value.link             = ansi(6, value.accent);
        value.quote            = blend(fg, bg, 0.35);
        value.selection        = blend(bg, fg, dark ? 0.18 : 0.12);
        value.thinking         = blend(fg, bg, 0.55);
        value.syn_keyword      = ansi(5, color::idx(5));
        value.syn_type         = ansi(6, color::idx(6));
        value.syn_string       = ansi(2, color::idx(2));
        value.syn_number       = ansi(3, color::idx(3));
        value.syn_comment      = blend(fg, bg, 0.55);
        value.syn_function     = ansi(4, color::idx(4));
        value.syn_operator     = ansi(6, color::idx(6));
        value.syn_constant     = ansi(3, color::idx(3));
        value.syn_variable     = fg;
        value.syn_property     = ansi(6, color::idx(6));
        value.syn_preprocessor = ansi(5, color::idx(5));
        value.syn_tag          = ansi(5, color::idx(5));
        value.syn_attribute    = ansi(3, color::idx(3));
        value.syn_added        = ansi(2, color::idx(2));
        value.syn_removed      = ansi(1, color::idx(1));
        return value;
    }

    void set_terminal_palette(terminal_palette const& palette) {
        palette_state() = palette;
    }

    terminal_palette const& current_terminal_palette() noexcept {
        return palette_state();
    }

    theme make_theme(std::string_view name) {
        if (name == "terminal") {
            return make_terminal_theme(palette_state());
        }
        for (auto const& entry : all_themes()) {
            if (entry.name == name) {
                return entry.value;
            }
        }
        return make_terminal_theme(palette_state());
    }

} // namespace dana::tui
