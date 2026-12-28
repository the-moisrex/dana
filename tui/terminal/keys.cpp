#include "keys.hpp"

#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dana::tui {

    namespace {

        // Both the kitty and xterm extended-key protocols encode modifiers as
        // `1 + bitmask`. The bitmask also carries caps/num lock (64/128), so a
        // switch on the raw value drops every modifier when Num Lock is on.
        std::uint8_t modifier_from_param(int value) {
            int const    bits = value > 0 ? value - 1 : 0;
            std::uint8_t mods = 0;
            if ((bits & 1) != 0) {
                mods |= mod_shift;
            }
            if ((bits & 2) != 0) {
                mods |= mod_alt;
            }
            if ((bits & 4) != 0) {
                mods |= mod_ctrl;
            }
            return mods;
        }

        key_kind letter_kind(char final) {
            switch (final) {
                case 'A': return key_kind::up;
                case 'B': return key_kind::down;
                case 'C': return key_kind::right;
                case 'D': return key_kind::left;
                case 'H': return key_kind::home;
                case 'F': return key_kind::end;
                case 'Z': return key_kind::backtab;
                default: return key_kind::unknown;
            }
        }

        key_kind tilde_kind(int number) {
            switch (number) {
                case 1:
                case 7: return key_kind::home;
                case 2: return key_kind::insert;
                case 3: return key_kind::del;
                case 4:
                case 8: return key_kind::end;
                case 5: return key_kind::page_up;
                case 6: return key_kind::page_down;
                case 11: return key_kind::f1;
                case 12: return key_kind::f2;
                case 13: return key_kind::f3;
                case 14: return key_kind::f4;
                case 15: return key_kind::f5;
                case 17: return key_kind::f6;
                case 18: return key_kind::f7;
                case 19: return key_kind::f8;
                case 20: return key_kind::f9;
                case 21: return key_kind::f10;
                case 23: return key_kind::f11;
                case 24: return key_kind::f12;
                default: return key_kind::unknown;
            }
        }

        // Decode one UTF-8 codepoint at `offset`. Returns 0 when the bytes are
        // incomplete (the caller waits for more).
        char32_t decode_one(std::string_view text, std::size_t offset, std::size_t& length) {
            if (offset >= text.size()) {
                return 0;
            }
            auto const lead = static_cast<std::uint8_t>(text[offset]);
            if (lead < 0x80U) {
                length = 1;
                return lead;
            }
            std::size_t count = 0;
            char32_t    cp    = 0;
            if ((lead & 0xE0U) == 0xC0U) {
                count = 2;
                cp    = lead & 0x1FU;
            } else if ((lead & 0xF0U) == 0xE0U) {
                count = 3;
                cp    = lead & 0x0FU;
            } else if ((lead & 0xF8U) == 0xF0U) {
                count = 4;
                cp    = lead & 0x07U;
            } else {
                length = 1;
                return U'\uFFFD';
            }
            if (offset + count > text.size()) {
                return 0;
            }
            for (std::size_t index = 1; index < count; ++index) {
                auto const next = static_cast<std::uint8_t>(text[offset + index]);
                if ((next & 0xC0U) != 0x80U) {
                    length = 1;
                    return U'\uFFFD';
                }
                cp = (cp << 6U) | (next & 0x3FU);
            }
            length = count;
            return cp;
        }

        // Map a codepoint reported by the kitty or xterm extended-key protocols
        // onto the decoder's key kinds. Text keys stay character events so the
        // composer receives them unchanged.
        void key_kind_from_code(int code, std::uint8_t mods, key_event& event) {
            switch (code) {
                case 13:
                case 57'414: event.kind = key_kind::enter; return;
                case 9: event.kind = (mods & mod_shift) != 0 ? key_kind::backtab : key_kind::tab; return;
                case 27: event.kind = key_kind::escape; return;
                case 8:
                case 127: event.kind = key_kind::backspace; return;
                default:
                    if (code > 0) {
                        event.kind = key_kind::character;
                        event.ch   = static_cast<char32_t>(code);
                    } else {
                        event.kind = key_kind::unknown;
                    }
                    return;
            }
        }

        bool parse_sgr_mouse(std::string_view params, bool press, mouse_event& out) {
            if (params.empty() || params.front() != '<') {
                return false;
            }
            int         values[3] = {0, 0, 0};
            int         count     = 0;
            std::size_t index     = 1;
            int         current   = 0;
            bool        digits    = false;
            while (index < params.size() && count < 3) {
                char const c = params[index];
                if (c >= '0' && c <= '9') {
                    current = current * 10 + (c - '0');
                    digits  = true;
                } else if (c == ';') {
                    values[count++] = current;
                    current         = 0;
                    digits          = false;
                } else {
                    break;
                }
                ++index;
            }
            if (digits) {
                values[count++] = current;
            }
            if (count < 3) {
                return false;
            }
            int const button = values[0];
            out.x            = values[1] - 1;
            out.y            = values[2] - 1;
            out.press        = press;
            out.motion       = (button & 32) != 0;
            out.button       = button & 3;
            out.wheel        = (button & 64) != 0;
            out.wheel_dir    = 0;
            if (out.wheel) {
                out.wheel_dir = (button & 1) != 0 ? 1 : -1;
            }
            return true;
        }

    } // namespace

    std::vector<key_event> key_decoder::feed(std::string_view bytes) {
        buffer_.append(bytes);
        std::vector<key_event> events;

        for (;;) {
            std::size_t consumed = 0;
            key_event   event;
            if (!parse_one(consumed, event) || consumed == 0) {
                break;
            }
            buffer_.erase(0, consumed);
            if (suppress_event_) {
                suppress_event_ = false;
                continue;
            }
            events.push_back(std::move(event));
        }
        return events;
    }

    std::vector<key_event> key_decoder::flush_pending() {
        std::vector<key_event> events;
        // Only a lone ESC is deferred; an incomplete CSI/SS3 or a paste body
        // stays buffered until the rest of its bytes arrive.
        if (pasting_ || buffer_.size() != 1 || static_cast<std::uint8_t>(buffer_[0]) != 0x1BU) {
            return events;
        }
        buffer_.clear();
        key_event event;
        event.kind = key_kind::escape;
        if (suppress_event_) {
            suppress_event_ = false;
            return events;
        }
        events.push_back(std::move(event));
        return events;
    }

    bool key_decoder::pending_escape() const {
        return !pasting_ && buffer_.size() == 1 && static_cast<std::uint8_t>(buffer_[0]) == 0x1BU;
    }

    bool key_decoder::parse_one(std::size_t& consumed, key_event& event) {
        consumed = 0;
        if (buffer_.empty()) {
            return false;
        }

        if (pasting_) {
            auto const end = buffer_.find("\x1b[201~");
            if (end == std::string::npos) {
                paste_.append(buffer_);
                consumed = buffer_.size();
                return false;
            }
            paste_.append(buffer_, 0, end);
            consumed    = end + 6;
            pasting_    = false;
            event.kind  = key_kind::paste;
            event.paste = std::move(paste_);
            paste_.clear();
            return true;
        }

        auto const first = static_cast<std::uint8_t>(buffer_[0]);

        if (first == 0x1B) {
            if (buffer_.size() == 1) {
                // Hold a lone ESC back: the terminal may be sending an
                // Alt+<key> sequence whose second byte lands in a later read.
                // flush_pending() turns it into a plain Escape once the input
                // timeout has elapsed with no further bytes.
                return false;
            }

            // ESC ESC is two Escape presses (the double-Esc interrupt), not an
            // Alt-modified Escape.
            if (buffer_[1] == 0x1B) {
                consumed   = 1;
                event.kind = key_kind::escape;
                return true;
            }

            // OSC replies (e.g. the color palette query answered after the
            // startup timeout) start with ESC ] and end with BEL or ST. Swallow
            // them so a late reply never leaks into the composer as keys.
            if (buffer_[1] == ']' && buffer_.size() >= 3 && buffer_[2] >= '0' && buffer_[2] <= '9') {
                std::size_t end      = std::string::npos;
                std::size_t term_len = 0;
                for (std::size_t index = 2; index < buffer_.size(); ++index) {
                    if (buffer_[index] == '\x07') {
                        end      = index;
                        term_len = 1;
                        break;
                    }
                    if (buffer_[index] == '\x1b' && index + 1 < buffer_.size() && buffer_[index + 1] == '\\') {
                        end      = index;
                        term_len = 2;
                        break;
                    }
                }
                if (end == std::string::npos) {
                    return false;
                }
                consumed        = end + term_len;
                suppress_event_ = true;
                return true;
            }

            if (buffer_[1] == '[') {
                // CSI: parameters then a final byte in 0x40..0x7E.
                std::size_t final_index = 2;
                while (final_index < buffer_.size()) {
                    auto const byte = static_cast<std::uint8_t>(buffer_[final_index]);
                    if (byte >= 0x40U && byte <= 0x7EU) {
                        break;
                    }
                    ++final_index;
                }
                if (final_index >= buffer_.size()) {
                    return false;
                }
                char const             final = buffer_[final_index];
                std::string_view const params(buffer_.data() + 2, final_index - 2);
                consumed = final_index + 1;

                if ((final == 'M' || final == 'm') && !params.empty() && params.front() == '<') {
                    mouse_event mouse;
                    if (parse_sgr_mouse(params, final == 'M', mouse)) {
                        event.kind  = key_kind::mouse;
                        event.mouse = mouse;
                        return true;
                    }
                    return false;
                }

                if (final == '~') {
                    if (params == "200") {
                        pasting_        = true;
                        suppress_event_ = true;
                        paste_.clear();
                        return true;
                    }
                    if (params == "201") {
                        return true;
                    }
                    // xterm modifyOtherKeys: `CSI 27 ; modifier ; key ~`.
                    int  values[3] = {0, 0, 0};
                    int  count     = 0;
                    int  current   = 0;
                    bool digits    = false;
                    for (char const c : params) {
                        if (c >= '0' && c <= '9') {
                            current = current * 10 + (c - '0');
                            digits  = true;
                        } else if (c == ';') {
                            if (count < 3) {
                                values[count++] = current;
                            }
                            current = 0;
                            digits  = false;
                        } else {
                            break;
                        }
                    }
                    if (digits && count < 3) {
                        values[count++] = current;
                    }
                    if (count >= 3 && values[0] == 27) {
                        event.mods = modifier_from_param(values[1]);
                        key_kind_from_code(values[2], event.mods, event);
                        return true;
                    }
                    event.kind = tilde_kind(values[0]);
                    return true;
                }

                if (final == 'u') {
                    // kitty keyboard protocol: `CSI key ; modifier u`.
                    int         key    = 0;
                    int         mod    = 0;
                    bool        digits = false;
                    std::size_t index  = 0;
                    while (index < params.size() && params[index] >= '0' && params[index] <= '9') {
                        key    = key * 10 + (params[index] - '0');
                        digits = true;
                        ++index;
                    }
                    if (index < params.size() && params[index] == ';') {
                        ++index;
                        while (index < params.size() && params[index] >= '0' && params[index] <= '9') {
                            mod = mod * 10 + (params[index] - '0');
                            ++index;
                        }
                    }
                    if (digits) {
                        event.mods = modifier_from_param(mod);
                        key_kind_from_code(key, event.mods, event);
                        return true;
                    }
                    event.kind = key_kind::unknown;
                    return true;
                }

                // Modifier parameter: `1;5A` is Ctrl+Up.
                std::uint8_t mods = 0;
                if (auto const semicolon = params.find(';'); semicolon != std::string_view::npos) {
                    int value = 0;
                    for (std::size_t index = semicolon + 1; index < params.size(); ++index) {
                        char const c = params[index];
                        if (c >= '0' && c <= '9') {
                            value = value * 10 + (c - '0');
                        } else {
                            break;
                        }
                    }
                    mods = modifier_from_param(value);
                }
                event.mods = mods;
                event.kind = letter_kind(final);
                return true;
            }

            if (buffer_[1] == 'O') {
                if (buffer_.size() < 3) {
                    return false;
                }
                char const final = buffer_[2];
                consumed         = 3;
                switch (final) {
                    case 'P': event.kind = key_kind::f1; return true;
                    case 'Q': event.kind = key_kind::f2; return true;
                    case 'R': event.kind = key_kind::f3; return true;
                    case 'S': event.kind = key_kind::f4; return true;
                    default: event.kind = letter_kind(final); return true;
                }
            }

            // Alt+Enter arrives as ESC followed by CR/LF when the terminal does
            // not report modifiers itself (the default legacy encoding).
            if (buffer_[1] == 0x0D || buffer_[1] == 0x0A) {
                consumed   = 2;
                event.kind = key_kind::enter;
                event.mods = mod_alt;
                return true;
            }

            // Alt+Backspace arrives as ESC followed by DEL/BS when the terminal
            // does not report modifiers itself (the default legacy encoding).
            if (buffer_[1] == 0x7F || buffer_[1] == 0x08) {
                consumed   = 2;
                event.kind = key_kind::backspace;
                event.mods = mod_alt;
                return true;
            }

            // Alt+<codepoint>.
            std::size_t    length = 0;
            char32_t const cp     = decode_one(buffer_, 1, length);
            if (cp == 0) {
                return false;
            }
            consumed   = 1 + length;
            event.kind = key_kind::character;
            event.ch   = cp;
            event.mods = mod_alt;
            return true;
        }

        if (first == 0x7F) {
            consumed   = 1;
            event.kind = key_kind::backspace;
            return true;
        }
        if (first == 0x08) {
            // Legacy Ctrl+Backspace is BS (0x08), the same byte as Ctrl+H. A
            // plain Backspace on the common terminals sends DEL (0x7F), so
            // treating BS as Ctrl+Backspace is the useful reading.
            consumed   = 1;
            event.kind = key_kind::backspace;
            event.mods = mod_ctrl;
            return true;
        }
        if (first == 0x0D) {
            consumed   = 1;
            event.kind = key_kind::enter;
            return true;
        }
        if (first == 0x0A) {
            // Ctrl+J is the universal newline fallback: Enter itself sends CR,
            // but Ctrl+J sends LF even on terminals without extended keys.
            consumed   = 1;
            event.kind = key_kind::enter;
            event.mods = mod_ctrl;
            return true;
        }
        if (first == 0x09) {
            consumed   = 1;
            event.kind = key_kind::tab;
            return true;
        }
        if (first > 0 && first < 0x1B) {
            consumed   = 1;
            event.kind = key_kind::character;
            event.ch   = static_cast<char32_t>('a' + first - 1);
            event.mods = mod_ctrl;
            return true;
        }
        if (first == 0x00) {
            consumed   = 1;
            event.kind = key_kind::character;
            event.ch   = U' ';
            event.mods = mod_ctrl;
            return true;
        }

        std::size_t    length = 0;
        char32_t const cp     = decode_one(buffer_, 0, length);
        if (cp == 0) {
            return false;
        }
        consumed   = length;
        event.kind = key_kind::character;
        event.ch   = cp;
        return true;
    }

} // namespace dana::tui
