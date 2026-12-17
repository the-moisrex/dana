#include "theme.hpp"

namespace dana::tui {

    theme make_theme() {
        theme value;
        value.bg        = color::rgb(0x0B, 0x0E, 0x14);
        value.panel     = color::rgb(0x11, 0x15, 0x1C);
        value.surface   = color::rgb(0x1B, 0x21, 0x2A);
        value.fg        = color::rgb(0xC7, 0xCC, 0xD6);
        value.muted     = color::rgb(0x6B, 0x72, 0x80);
        value.accent    = color::rgb(0x7A, 0xA2, 0xF7);
        value.user      = color::rgb(0x9E, 0xCE, 0x6A);
        value.assistant = color::rgb(0xC7, 0xCC, 0xD6);
        value.tool      = color::rgb(0xE0, 0xAF, 0x68);
        value.success   = color::rgb(0x9E, 0xCE, 0x6A);
        value.warning   = color::rgb(0xE5, 0xC0, 0x7B);
        value.error     = color::rgb(0xF7, 0x76, 0x8E);
        value.border    = color::rgb(0x2A, 0x2F, 0x3A);
        value.code_bg   = color::rgb(0x16, 0x1B, 0x22);
        value.code_fg   = color::rgb(0x7D, 0xC7, 0xE0);
        value.link      = color::rgb(0x6C, 0xB6, 0xF0);
        value.quote     = color::rgb(0x9A, 0xA3, 0xB2);
        value.selection = color::rgb(0x1F, 0x2A, 0x3D);
        value.thinking  = color::rgb(0x56, 0x5F, 0x6E);
        return value;
    }

} // namespace dana::tui
