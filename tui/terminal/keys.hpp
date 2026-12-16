#pragma once

// Byte stream -> key events. The decoder is pure (no IO), so it is unit-testable
// and the terminal layer only has to feed it whatever `read(2)` returned.

#include "../types.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace dana::tui {

    class key_decoder {
      public:
        std::vector<key_event> feed(std::string_view bytes);

        // A lone trailing ESC is held back in the buffer: the terminal may be
        // in the middle of an Alt+<key> sequence (ESC then DEL/BS arrives in a
        // second read). Call this once the input timeout has elapsed with no
        // further bytes to emit the buffered ESC as a plain Escape key.
        std::vector<key_event> flush_pending();

        // True when a lone ESC is buffered, waiting to see whether the next
        // byte turns it into an Alt+<key> sequence.
        [[nodiscard]] bool pending_escape() const;

      private:
        // Returns true when a complete event was produced. `consumed` is the
        // number of bytes it used; 0 means "need more bytes".
        bool parse_one(std::size_t& consumed, key_event& event);

        std::string buffer_;
        bool        pasting_        = false;
        bool        suppress_event_ = false;
        std::string paste_;
    };

} // namespace dana::tui
